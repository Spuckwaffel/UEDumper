local function Follow(match, displacementOffset, instructionSize)
	return match + instructionSize + Process.ReadI32(match + displacementOffset)
end

Find["GNames"] = function()
	for _, match in ipairs(Process.FindPattern("48 8D 0D ? ? ? ? E8 ? ? ? ? C6 05 ? ? ? ? 01")) do
		local pool = Follow(match, 3, 7)

		if Process.ReadU64(pool + 0x10) ~= 0 then
			return pool
		end
	end
end

Find["GObjects"] = function()
	for _, match in ipairs(Process.FindPattern("48 8B 05 ? ? ? ? 48 8B 0C C8 48 8D 04 D1")) do
		local objects = Follow(match, 3, 7)
		local maximum = Process.ReadI32(objects + 0x10)
		local count = Process.ReadI32(objects + 0x14)

		if count > 0 and count <= maximum then
			return objects
		end
	end
end

Find["GWorld"] = function()
	local matches = Process.FindPattern("48 8B 1D ? ? ? ? 48 85 DB 74 ? 41 B0 01")

	if #matches == 1 then
		return Follow(matches[1], 3, 7)
	end

	Log("GWorld: " .. #matches .. " matches, the signature isn't unique")
end
