local characterKeys = { 0x4B, 0x91, 0x2E, 0xD7 }

Decrypt["FName.Header"] = function(value, address)
	return value ~ 0x3A40
end

Decrypt["FName.Character"] = function(character, position, length, wide)
	local key = characterKeys[position % 4 + 1]

	if wide then
		return character ~ (key * 0x101)
	end

	return (character ~ key ~ length) & 0xFF
end
