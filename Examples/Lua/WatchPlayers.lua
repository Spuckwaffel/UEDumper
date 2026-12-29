local interval = 1000

while true do
	local world = GetWorld()
	local gameState = world and world.GameState

	if gameState then
		print(world:GetName(), #gameState.PlayerArray .. " players")
	else
		print("No match is running")
	end

	Sleep(interval)
end
