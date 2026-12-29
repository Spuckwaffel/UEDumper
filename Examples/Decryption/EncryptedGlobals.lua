local worldKeys = Process.Base() + 0x8BC4D40

local function DecryptGlobal(value, keyAddress)
	if value == 0 then
		return 0
	end

	local xorKey = Process.ReadU64(keyAddress)
	local addKey = Process.ReadU64(keyAddress + 8)

	return Bits.Bswap64(value ~ xorKey) - addKey
end

Decrypt["GWorld"] = function(value, address)
	return DecryptGlobal(value, worldKeys)
end

Decrypt["GNames.Address"] = function(value, address)
	return DecryptGlobal(Process.ReadU64(address), worldKeys + 0x10)
end
