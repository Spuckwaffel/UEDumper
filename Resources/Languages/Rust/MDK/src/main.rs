use mdk::*;

fn main() {
    let process = std::env::args().nth(1).unwrap_or_else(|| layout::PROCESS_NAME.to_owned());

    if process.is_empty() {
        eprintln!("Usage: mdktest <process name or PID>");
        std::process::exit(1);
    }

    if let Err(error) = memory::attach(&process) {
        eprintln!("Couldn't attach to {process}: {error}");
        std::process::exit(1);
    }

    println!("Attached to {} (PID {}), base 0x{:X}", memory::process_name(), memory::process_id(), memory::module_base("").unwrap_or(0));

    let Some(runtime) = Runtime::new() else {
        eprintln!("GObjects and GNames couldn't be read");
        std::process::exit(1);
    };

    println!("GObjects              {} objects", runtime.object_count());

    for index in 0..5 {
        println!("  [{index}] {}", runtime.full_name_of(runtime.object_at(index)));
    }

    let world = runtime.find_world();
    println!("UWorld                {:?}", world);
    println!("  Name                {}", runtime.full_name_of(world));

    //@if UWorld.PersistentLevel ULevel.Actors
    if let Some(level) = read_member!(world, UWorld, PersistentLevel) {
        println!("  PersistentLevel     {:?}", level);

        if let Some(actors) = read_member!(level, ULevel, Actors) {
            println!("  Actors              {}", actors.len());

            for (index, actor) in actors.range(0, 10).into_iter().enumerate() {
                println!("    [{index}] {:?} {}", actor, runtime.name_of(actor));
            }
        }
    }
    //@end

    //@if UWorld.OwningGameInstance UGameInstance.LocalPlayers UPlayer.PlayerController APlayerController.AcknowledgedPawn
    let controller = read_member!(world, UWorld, OwningGameInstance)
        .and_then(|instance| read_member!(instance, UGameInstance, LocalPlayers))
        .and_then(|players| players.get(0))
        .and_then(|player| read_member!(player, UPlayer, PlayerController));

    if let Some(controller) = controller {
        println!("  PlayerController    {:?}", controller);

        let pawn = read_member!(controller, APlayerController, AcknowledgedPawn);
        println!("  Pawn                {}", runtime.full_name_of(pawn.unwrap_or(Ptr::null())));

        //@if AActor.RootComponent USceneComponent.RelativeLocation FVector.X FVector.Y FVector.Z
        if let Some(location) = pawn.and_then(|pawn| read_member!(pawn, AActor, RootComponent)).and_then(|root| read_member!(root, USceneComponent, RelativeLocation)) {
            println!("  Location            {:.1} {:.1} {:.1}", { location.X }, { location.Y }, { location.Z });
        }
        //@end
    }
    //@end
}
