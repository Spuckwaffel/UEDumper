import os
import socket
import struct
import sys

PROTOCOL_VERSION = 1
CAPABILITY_MODULES = 1
CAPABILITY_REGIONS = 2
CAPABILITY_WRITE = 4
MAX_READ_ENTRY_SIZE = 16 * 1024 * 1024
MAX_REQUEST_SIZE = 64 * 1024 * 1024

STATUS_OK = 0
STATUS_NOT_FOUND = 1
STATUS_ACCESS_DENIED = 2
STATUS_NO_MAIN_MODULE = 3
STATUS_NOT_SUPPORTED = 4
STATUS_FAILED = 5

OPCODE_HELLO = 0x01
OPCODE_LIST_PROCESSES = 0x02
OPCODE_ATTACH = 0x03
OPCODE_MODULES = 0x04
OPCODE_REGIONS = 0x05
OPCODE_READ = 0x06
OPCODE_WRITE = 0x07


class MalformedRequest(Exception):
    pass


class RequestReader:
    def __init__(self, body):
        self.body = body
        self.offset = 0

    def take(self, count):
        if self.offset + count > len(self.body):
            raise MalformedRequest()
        chunk = self.body[self.offset:self.offset + count]
        self.offset += count
        return chunk

    def u32(self):
        return struct.unpack("<I", self.take(4))[0]

    def u64(self):
        return struct.unpack("<Q", self.take(8))[0]

    def finish(self):
        if self.offset != len(self.body):
            raise MalformedRequest()


def encode_string(text):
    encoded = text.encode("utf-8", "replace")[:0xFFFF]
    return struct.pack("<H", len(encoded)) + encoded


def encode_module(module):
    name, path, base, size = module
    return encode_string(name) + encode_string(path) + struct.pack("<QQ", base, size)


if sys.platform == "win32":
    import ctypes
    from ctypes import wintypes

    kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)

    TH32CS_SNAPPROCESS = 0x2
    TH32CS_SNAPMODULE = 0x8
    TH32CS_SNAPMODULE32 = 0x10
    INVALID_HANDLE_VALUE = ctypes.c_void_p(-1).value
    ERROR_ACCESS_DENIED = 5
    PROCESS_ACCESS = 0x0010 | 0x0020 | 0x0008 | 0x1000
    MEM_COMMIT = 0x1000
    MEM_PRIVATE = 0x20000
    MAX_PATH = 260
    PROTECTION_TEXT = {
        0x02: "r--",
        0x04: "rw-",
        0x08: "rw-",
        0x10: "--x",
        0x20: "r-x",
        0x40: "rwx",
        0x80: "rwx",
    }

    class ProcessEntry32(ctypes.Structure):
        _fields_ = [
            ("dwSize", wintypes.DWORD),
            ("cntUsage", wintypes.DWORD),
            ("th32ProcessID", wintypes.DWORD),
            ("th32DefaultHeapID", ctypes.c_size_t),
            ("th32ModuleID", wintypes.DWORD),
            ("cntThreads", wintypes.DWORD),
            ("th32ParentProcessID", wintypes.DWORD),
            ("pcPriClassBase", wintypes.LONG),
            ("dwFlags", wintypes.DWORD),
            ("szExeFile", wintypes.WCHAR * MAX_PATH),
        ]

    class ModuleEntry32(ctypes.Structure):
        _fields_ = [
            ("dwSize", wintypes.DWORD),
            ("th32ModuleID", wintypes.DWORD),
            ("th32ProcessID", wintypes.DWORD),
            ("GlblcntUsage", wintypes.DWORD),
            ("ProccntUsage", wintypes.DWORD),
            ("modBaseAddr", ctypes.c_void_p),
            ("modBaseSize", wintypes.DWORD),
            ("hModule", wintypes.HMODULE),
            ("szModule", wintypes.WCHAR * 256),
            ("szExePath", wintypes.WCHAR * MAX_PATH),
        ]

    class MemoryBasicInformation(ctypes.Structure):
        _fields_ = [
            ("BaseAddress", ctypes.c_void_p),
            ("AllocationBase", ctypes.c_void_p),
            ("AllocationProtect", wintypes.DWORD),
            ("PartitionId", wintypes.WORD),
            ("RegionSize", ctypes.c_size_t),
            ("State", wintypes.DWORD),
            ("Protect", wintypes.DWORD),
            ("Type", wintypes.DWORD),
        ]

    kernel32.CreateToolhelp32Snapshot.restype = wintypes.HANDLE
    kernel32.CreateToolhelp32Snapshot.argtypes = [wintypes.DWORD, wintypes.DWORD]
    kernel32.Process32FirstW.argtypes = [wintypes.HANDLE, ctypes.POINTER(ProcessEntry32)]
    kernel32.Process32NextW.argtypes = [wintypes.HANDLE, ctypes.POINTER(ProcessEntry32)]
    kernel32.Module32FirstW.argtypes = [wintypes.HANDLE, ctypes.POINTER(ModuleEntry32)]
    kernel32.Module32NextW.argtypes = [wintypes.HANDLE, ctypes.POINTER(ModuleEntry32)]
    kernel32.OpenProcess.restype = wintypes.HANDLE
    kernel32.OpenProcess.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
    kernel32.CloseHandle.argtypes = [wintypes.HANDLE]
    kernel32.ReadProcessMemory.argtypes = [
        wintypes.HANDLE, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t,
        ctypes.POINTER(ctypes.c_size_t),
    ]
    kernel32.WriteProcessMemory.argtypes = [
        wintypes.HANDLE, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t,
        ctypes.POINTER(ctypes.c_size_t),
    ]
    kernel32.VirtualQueryEx.restype = ctypes.c_size_t
    kernel32.VirtualQueryEx.argtypes = [
        wintypes.HANDLE, ctypes.c_void_p,
        ctypes.POINTER(MemoryBasicInformation), ctypes.c_size_t,
    ]
    kernel32.K32GetMappedFileNameW.restype = wintypes.DWORD
    kernel32.K32GetMappedFileNameW.argtypes = [
        wintypes.HANDLE, ctypes.c_void_p, wintypes.LPWSTR, wintypes.DWORD,
    ]

    def list_processes():
        processes = []
        snapshot = kernel32.CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0)
        if snapshot == INVALID_HANDLE_VALUE:
            return processes

        own_process_id = os.getpid()
        process_entry = ProcessEntry32()
        process_entry.dwSize = ctypes.sizeof(process_entry)
        has_entry = kernel32.Process32FirstW(snapshot, ctypes.byref(process_entry))
        while has_entry:
            process_id = process_entry.th32ProcessID
            if process_id not in (0, own_process_id):
                processes.append((process_id, process_entry.cntThreads, process_entry.szExeFile))
            has_entry = kernel32.Process32NextW(snapshot, ctypes.byref(process_entry))

        kernel32.CloseHandle(snapshot)
        return processes

    def snapshot_modules(process_id):
        modules = []
        snapshot = kernel32.CreateToolhelp32Snapshot(
            TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, process_id)
        if snapshot == INVALID_HANDLE_VALUE:
            return modules

        module_entry = ModuleEntry32()
        module_entry.dwSize = ctypes.sizeof(module_entry)
        has_entry = kernel32.Module32FirstW(snapshot, ctypes.byref(module_entry))
        while has_entry:
            modules.append((
                module_entry.szModule,
                module_entry.szExePath,
                module_entry.modBaseAddr or 0,
                module_entry.modBaseSize,
            ))
            has_entry = kernel32.Module32NextW(snapshot, ctypes.byref(module_entry))

        kernel32.CloseHandle(snapshot)
        return modules

    class Backend:
        def __init__(self):
            self.process_id = 0
            self.process_handle = None

        def attached(self):
            return self.process_handle is not None

        def detach(self):
            if self.process_handle is not None:
                kernel32.CloseHandle(self.process_handle)
            self.process_handle = None
            self.process_id = 0

        def attach(self, process_id):
            self.detach()
            if process_id == 0:
                return STATUS_NOT_FOUND, None

            process_handle = kernel32.OpenProcess(PROCESS_ACCESS, False, process_id)
            if not process_handle:
                denied = ctypes.get_last_error() == ERROR_ACCESS_DENIED
                return (STATUS_ACCESS_DENIED if denied else STATUS_NOT_FOUND), None

            modules = snapshot_modules(process_id)
            if not modules:
                kernel32.CloseHandle(process_handle)
                return STATUS_NO_MAIN_MODULE, None

            process_name = next(
                (name for listed_id, _, name in list_processes() if listed_id == process_id),
                "",
            )
            self.process_id = process_id
            self.process_handle = process_handle
            return STATUS_OK, (process_name, modules[0])

        def modules(self):
            return snapshot_modules(self.process_id)

        def regions(self):
            regions = []
            information = MemoryBasicInformation()
            address = 0
            while kernel32.VirtualQueryEx(
                    self.process_handle, ctypes.c_void_p(address),
                    ctypes.byref(information), ctypes.sizeof(information)
            ) == ctypes.sizeof(information):
                region_base = information.BaseAddress or 0
                if information.State == MEM_COMMIT:
                    path = ""
                    if information.Type != MEM_PRIVATE:
                        mapped_path = ctypes.create_unicode_buffer(MAX_PATH)
                        if kernel32.K32GetMappedFileNameW(
                                self.process_handle, information.BaseAddress,
                                mapped_path, MAX_PATH):
                            path = mapped_path.value
                    protection = PROTECTION_TEXT.get(information.Protect & 0xFF, "---")
                    regions.append((region_base, information.RegionSize, protection, path))

                next_address = region_base + information.RegionSize
                if next_address <= address:
                    break
                address = next_address
            return regions

        def read(self, address, size):
            if size == 0:
                return b""
            buffer = ctypes.create_string_buffer(size)
            bytes_read = ctypes.c_size_t(0)
            succeeded = kernel32.ReadProcessMemory(
                self.process_handle, ctypes.c_void_p(address), buffer, size,
                ctypes.byref(bytes_read))
            if not succeeded or bytes_read.value != size:
                return None
            return buffer.raw

        def write(self, address, payload):
            if not payload:
                return True
            bytes_written = ctypes.c_size_t(0)
            succeeded = kernel32.WriteProcessMemory(
                self.process_handle, ctypes.c_void_p(address), payload, len(payload),
                ctypes.byref(bytes_written))
            return bool(succeeded) and bytes_written.value == len(payload)

else:
    def proc_path(process_id, entry):
        return f"/proc/{process_id}/{entry}"

    def file_name(path):
        return path.replace("\\", "/").rsplit("/", 1)[-1]

    def read_text(path, mode="r"):
        try:
            with open(path, mode) as opened_file:
                return opened_file.read()
        except OSError:
            return b"" if "b" in mode else ""

    def executable_path(process_id):
        try:
            path = os.readlink(proc_path(process_id, "exe"))
        except OSError:
            return ""
        return path.removesuffix(" (deleted)")

    def process_name(process_id):
        comm_name = read_text(proc_path(process_id, "comm")).split("\n", 1)[0]
        lower_comm = comm_name.lower()

        executable_name = file_name(executable_path(process_id))
        if executable_name and executable_name.lower().startswith(lower_comm):
            return executable_name

        command_line = read_text(proc_path(process_id, "cmdline"), "rb")
        argument_zero = command_line.split(b"\0", 1)[0].decode("utf-8", "replace")
        argument_name = file_name(argument_zero)
        if argument_name and argument_name.lower().startswith(lower_comm):
            return argument_name
        if argument_name.lower().endswith(".exe"):
            return argument_name

        return comm_name

    def thread_count(process_id):
        try:
            return sum(1 for entry in os.listdir(proc_path(process_id, "task")) if entry.isdigit())
        except OSError:
            return 0

    def list_processes():
        processes = []
        own_process_id = os.getpid()
        for entry in os.listdir("/proc"):
            if not entry.isdigit() or int(entry) in (0, own_process_id):
                continue
            process_id = int(entry)
            name = process_name(process_id)
            if name:
                processes.append((process_id, thread_count(process_id), name))
        return processes

    def read_maps(process_id):
        regions = []
        for line in read_text(proc_path(process_id, "maps")).splitlines():
            fields = line.split(maxsplit=5)
            if len(fields) < 5 or "-" not in fields[0]:
                continue
            start_text, end_text = fields[0].split("-", 1)
            region_base = int(start_text, 16)
            path = fields[5].strip() if len(fields) > 5 else ""
            regions.append((region_base, int(end_text, 16) - region_base, fields[1][:3], path))
        return regions

    class Backend:
        def __init__(self):
            self.process_id = 0
            self.memory_file = -1

        def attached(self):
            return self.process_id != 0

        def detach(self):
            if self.memory_file >= 0:
                os.close(self.memory_file)
            self.memory_file = -1
            self.process_id = 0

        def attach(self, process_id):
            self.detach()
            if process_id == 0 or not os.path.exists(proc_path(process_id, "")):
                return STATUS_NOT_FOUND, None

            try:
                memory_file = os.open(proc_path(process_id, "mem"), os.O_RDWR | os.O_CLOEXEC)
            except OSError:
                try:
                    memory_file = os.open(proc_path(process_id, "mem"), os.O_RDONLY | os.O_CLOEXEC)
                except FileNotFoundError:
                    return STATUS_NOT_FOUND, None
                except OSError:
                    return STATUS_ACCESS_DENIED, None

            name = process_name(process_id)
            image_path = executable_path(process_id)
            regions = read_maps(process_id)

            def lowest_region(matches):
                candidates = [region for region in regions if matches(region[3])]
                return min(candidates, key=lambda region: region[0], default=None)

            main_region = lowest_region(lambda path: bool(path) and file_name(path).lower() == name.lower())

            if main_region is None:
                main_region = lowest_region(lambda path: bool(image_path) and path == image_path)

            if main_region is None:
                os.close(memory_file)
                return STATUS_NO_MAIN_MODULE, None

            self.process_id = process_id
            self.memory_file = memory_file
            main_path = main_region[3]
            return STATUS_OK, (name, (file_name(main_path), main_path, main_region[0], 0))

        def modules(self):
            modules = {}
            for region_base, region_size, _, path in read_maps(self.process_id):
                if not path.startswith("/"):
                    continue
                region_end = region_base + region_size
                if path in modules:
                    known_base, known_end = modules[path]
                    modules[path] = (min(known_base, region_base), max(known_end, region_end))
                else:
                    modules[path] = (region_base, region_end)
            return [
                (file_name(path), path, module_base, module_end - module_base)
                for path, (module_base, module_end) in modules.items()
            ]

        def regions(self):
            return read_maps(self.process_id)

        def read(self, address, size):
            if size == 0:
                return b""
            try:
                content = os.pread(self.memory_file, size, address)
            except (OSError, OverflowError):
                return None
            return content if len(content) == size else None

        def write(self, address, payload):
            if not payload:
                return True
            try:
                return os.pwrite(self.memory_file, payload, address) == len(payload)
            except (OSError, OverflowError):
                return False


def handle_hello(backend, reader):
    reader.u32()
    reader.finish()
    capabilities = CAPABILITY_MODULES | CAPABILITY_REGIONS | CAPABILITY_WRITE
    return bytes([STATUS_OK]) + struct.pack("<II", PROTOCOL_VERSION, capabilities)


def handle_list_processes(backend, reader):
    reader.finish()
    processes = list_processes()
    response = bytearray([STATUS_OK])
    response += struct.pack("<I", len(processes))
    for process_id, threads, name in processes:
        response += struct.pack("<II", process_id, threads) + encode_string(name)
    return bytes(response)


def handle_attach(backend, reader):
    process_id = reader.u32()
    reader.finish()
    status, attach_result = backend.attach(process_id)
    if status != STATUS_OK:
        return bytes([status])
    name, main_module = attach_result
    return bytes([STATUS_OK]) + encode_string(name) + encode_module(main_module)


def handle_modules(backend, reader):
    reader.finish()
    if not backend.attached():
        return bytes([STATUS_NOT_FOUND])
    modules = backend.modules()
    response = bytearray([STATUS_OK])
    response += struct.pack("<I", len(modules))
    for module in modules:
        response += encode_module(module)
    return bytes(response)


def handle_regions(backend, reader):
    reader.finish()
    if not backend.attached():
        return bytes([STATUS_NOT_FOUND])
    regions = backend.regions()
    response = bytearray([STATUS_OK])
    response += struct.pack("<I", len(regions))
    for region_base, region_size, protection, path in regions:
        response += struct.pack("<QQ", region_base, region_size)
        response += encode_string(protection) + encode_string(path)
    return bytes(response)


def handle_read(backend, reader):
    entry_count = reader.u32()
    entries = []
    for _ in range(entry_count):
        address = reader.u64()
        size = reader.u32()
        if size > MAX_READ_ENTRY_SIZE:
            raise MalformedRequest()
        entries.append((address, size))
    reader.finish()
    if not backend.attached():
        return bytes([STATUS_NOT_FOUND])

    response = bytearray([STATUS_OK])
    for address, size in entries:
        content = backend.read(address, size)
        if content is None:
            response.append(0)
        else:
            response.append(1)
            response += content
    return bytes(response)


def handle_write(backend, reader):
    address = reader.u64()
    size = reader.u32()
    payload = reader.take(size)
    reader.finish()
    if not backend.attached():
        return bytes([STATUS_NOT_FOUND])
    return bytes([STATUS_OK if backend.write(address, payload) else STATUS_FAILED])


HANDLERS = {
    OPCODE_HELLO: handle_hello,
    OPCODE_LIST_PROCESSES: handle_list_processes,
    OPCODE_ATTACH: handle_attach,
    OPCODE_MODULES: handle_modules,
    OPCODE_REGIONS: handle_regions,
    OPCODE_READ: handle_read,
    OPCODE_WRITE: handle_write,
}


def handle_request(backend, request):
    if not request:
        return bytes([STATUS_FAILED])
    handler = HANDLERS.get(request[0])
    if handler is None:
        return bytes([STATUS_NOT_SUPPORTED])
    try:
        return handler(backend, RequestReader(memoryview(request)[1:]))
    except MalformedRequest:
        return bytes([STATUS_FAILED])


def receive_exact(client, count):
    received = bytearray()
    while len(received) < count:
        chunk = client.recv(min(count - len(received), 1 << 20))
        if not chunk:
            return None
        received += chunk
    return bytes(received)


def send_response(client, response):
    client.sendall(struct.pack("<I", len(response)) + response)


def serve_client(client):
    backend = Backend()
    try:
        while True:
            header = receive_exact(client, 4)
            if header is None:
                return
            length = struct.unpack("<I", header)[0]
            if length > MAX_REQUEST_SIZE:
                send_response(client, bytes([STATUS_FAILED]))
                return
            request = receive_exact(client, length)
            if request is None:
                return
            send_response(client, handle_request(backend, request))
    except OSError:
        return
    finally:
        backend.detach()


def parse_address(arguments):
    host = "127.0.0.1"
    port = 7878
    if len(arguments) >= 2:
        host, port = arguments[0], int(arguments[1])
    elif len(arguments) == 1:
        host_text, separator, port_text = arguments[0].rpartition(":")
        if separator:
            host = host_text
        port = int(port_text)
    return host, port


def main():
    try:
        host, port = parse_address(sys.argv[1:])
    except ValueError:
        print(f"usage: {sys.argv[0]} [host] [port] | [host:port] | [port]", file=sys.stderr)
        return 1

    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as listener:
        listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        listener.bind((host, port))
        listener.listen(1)
        print(f"Memory provider listening on {host}:{port}", flush=True)
        while True:
            client, _ = listener.accept()
            with client:
                client.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
                serve_client(client)


if __name__ == "__main__":
    sys.exit(main())
