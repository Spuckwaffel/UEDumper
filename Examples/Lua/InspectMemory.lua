local bytesToShow = 0x100

local module = Process.MainModule()
local object = GetWorld()

if not object then
	print("No world is loaded")
	return
end

local function Describe(value)
	if value >= module.Base and value < module.Base + module.Size then
		return "module + " .. Hex(value - module.Base)
	end

	if value > 0x10000 and value < 0x7FFFFFFFFFFF then
		local target = Process.ReadU64(value)

		if target >= module.Base and target < module.Base + module.Size then
			return "pointer to an object, vtable module + " .. Hex(target - module.Base)
		end
	end

	return ""
end

local address = object:Address()
print(object:GetPathName(), Hex(address))

for offset = 0, bytesToShow - 8, 8 do
	local value = Process.ReadU64(address + offset)

	print(("+0x%03X  %016X  %s"):format(offset, value, Describe(value)))
end
