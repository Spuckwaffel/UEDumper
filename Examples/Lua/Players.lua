---@param pawn APawn
---@return string
local function LocationText(pawn)
	local location = pawn.RootComponent.RelativeLocation

	return math.floor(location.X) .. ", " .. math.floor(location.Y) .. ", " .. math.floor(location.Z)
end

local world = GetWorld()
if not world then
	print("No world is loaded")
	return
end

local gameState = world.GameState
if not gameState then
	print("The world has no game state")
	return
end

for index, player in ipairs(gameState.PlayerArray) do
	local pawn = player.PawnPrivate

	if pawn and pawn.RootComponent then
		print(index, player.PlayerNamePrivate, pawn:GetName(), LocationText(pawn))
	else
		print(index, player.PlayerNamePrivate, "no pawn")
	end
end
