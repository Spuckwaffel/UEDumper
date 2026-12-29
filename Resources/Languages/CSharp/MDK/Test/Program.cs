using System.Globalization;
using Unreal;

var process = args.Length > 0 ? args[0] : Layout.ProcessName;

if (process.Length == 0)
{
    Console.Error.WriteLine("Usage: MDKTest <process name or PID>");
    return 1;
}

Runtime runtime;

try
{
    Memory.Attach(process);
    Console.WriteLine($"Attached to {Memory.ProcessName} (PID {Memory.ProcessId}), base 0x{Memory.ModuleBase():X}");

    runtime = new Runtime();
}
catch (AttachException error)
{
    Console.Error.WriteLine($"Couldn't attach to {process}: {error.Message}");
    return 1;
}
catch (InvalidOperationException error)
{
    Console.Error.WriteLine(error.Message);
    return 1;
}

Console.WriteLine($"GObjects              {runtime.ObjectCount} objects");

for (var index = 0; index < 5; index++)
    Console.WriteLine($"  [{index}] {runtime.FullNameOf(runtime.ObjectAt(index))}");

var found = runtime.FindWorld();
Console.WriteLine($"UWorld                {found}");
Console.WriteLine($"  Name                {runtime.FullNameOf(found)}");

//@if UWorld.PersistentLevel ULevel.Actors
if (found?.Cast<UWorld>().PersistentLevel is { } level)
{
    Console.WriteLine($"  PersistentLevel     {level}");
    Console.WriteLine($"  Actors              {level.Actors.Count}");

    foreach (var (actor, index) in level.Actors.Take(10).Select((actor, index) => (actor, index)))
        Console.WriteLine($"    [{index}] {actor?.ToString() ?? "0x0"} {runtime.NameOf(actor)}");
}
//@end

//@if UWorld.OwningGameInstance UGameInstance.LocalPlayers UPlayer.PlayerController APlayerController.AcknowledgedPawn
if (found?.Cast<UWorld>().OwningGameInstance?.LocalPlayers.FirstOrDefault()?.PlayerController is { } controller)
{
    var pawn = controller.AcknowledgedPawn;

    Console.WriteLine($"  PlayerController    {controller}");
    Console.WriteLine($"  Pawn                {runtime.FullNameOf(pawn)}");

    //@if AActor.RootComponent USceneComponent.RelativeLocation FVector.X FVector.Y FVector.Z
    if (pawn?.RootComponent?.RelativeLocation is { } location)
        Console.WriteLine(string.Create(CultureInfo.InvariantCulture, $"  Location            {location.X:F1} {location.Y:F1} {location.Z:F1}"));
    //@end
}
//@end

return 0;
