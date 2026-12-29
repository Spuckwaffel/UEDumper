local objectKey = Process.ReadU64(Process.Base() + 0x8A2C480)

local function DecryptPointer(value)
	if value == 0 then
		return 0
	end

	return Bits.Ror64(value ~ objectKey, 17)
end

Decrypt["GObjects.Objects"] = function(value, address)
	return value ~ 0x5A17C3D4E5F6
end

Decrypt["UObject.ClassPrivate"] = function(value, address)
	return DecryptPointer(value)
end

Decrypt["UObject.OuterPrivate"] = function(value, address)
	return DecryptPointer(value)
end

Decrypt["FName.ComparisonIndex"] = function(value, address)
	return (Bits.Rol32(value, 5) - 0x1F3D5B79) & 0xFFFFFFFF
end
