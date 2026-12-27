use jkc_ingest::{store, Frame};
use std::{process::ExitCode, time::Duration};
use tokio::time::{interval, MissedTickBehavior};

#[tokio::main(flavor = "current_thread")]
async fn main() -> ExitCode {
    let args: Vec<_> = std::env::args().skip(1).collect();
    if args.len() == 2 && args[0] == "--peer-plan" {
        return match jkc_ingest::peer::plan_once(args[1].clone().into()).await {
            Ok(()) => ExitCode::SUCCESS,
            Err(e) => {
                eprintln!("{e}");
                ExitCode::FAILURE
            }
        };
    }
    if args.len() == 2 && args[0] == "--peer-replay" {
        return match jkc_ingest::peer::replay_once(args[1].clone().into()).await {
            Ok(()) => ExitCode::SUCCESS,
            Err(e) => {
                eprintln!("{e}");
                ExitCode::FAILURE
            }
        };
    }
    if args.len() == 2 && args[0] == "--peer-fetch" {
        return match jkc_ingest::peer::fetch_once(args[1].clone().into()).await {
            Ok(()) => ExitCode::SUCCESS,
            Err(e) => {
                eprintln!("{e}");
                ExitCode::FAILURE
            }
        };
    }
    if args.len() == 2 && args[0] == "--peer-once" {
        return match jkc_ingest::peer::run(args[1].clone().into()).await {
            Ok(()) => ExitCode::SUCCESS,
            Err(e) => {
                eprintln!("{e}");
                ExitCode::FAILURE
            }
        };
    }
    if args.is_empty() {
        println!("disabled; use --once or --timed for local synthetic replay");
        return ExitCode::SUCCESS;
    }
    if args.len() == 2
        && matches!(
            args[0].as_str(),
            "--check-batch" | "--apply-batch" | "--recover-slot"
        )
    {
        return match jkc_ingest::maintenance::run(&args[0], args[1].clone().into()).await {
            Ok(()) => ExitCode::SUCCESS,
            Err(e) => {
                eprintln!("{e}");
                ExitCode::FAILURE
            }
        };
    }
    if args.len() == 2 && args[0] == "--serve" {
        return match jkc_ingest::worker::serve(args[1].clone().into()).await {
            Ok(()) => ExitCode::SUCCESS,
            Err(message) => {
                eprintln!("{message}");
                ExitCode::FAILURE
            }
        };
    }
    if args.len() != 1 || !matches!(args[0].as_str(), "--once" | "--timed") {
        return ExitCode::FAILURE;
    }
    let Ok(pool) = store::connect().await else {
        eprintln!("local replay database unavailable");
        return ExitCode::FAILURE;
    };
    let mut tick = interval(Duration::from_secs(5));
    tick.set_missed_tick_behavior(MissedTickBehavior::Delay);
    let replay = async {
        store::init(&pool).await?;
        let mut ok = true;
        for frame in serde_json::from_str::<Vec<Frame>>(include_str!("../synthetic.json"))
            .expect("built-in synthetic data")
        {
            if args[0] == "--timed" {
                tick.tick().await;
            }
            let report = store::run(&pool, frame).await?;
            println!(
                "accepted={} rejected={} staged={} daily={} incomplete={:?}",
                report.batch.points.len(),
                report.batch.rejected,
                report.staged,
                report.daily,
                report.batch.failed
            );
            ok &= report.batch.failed.is_empty() && report.batch.rejected == 0;
        }
        Ok::<_, sqlx::Error>(ok)
    };
    let result = tokio::select! {
        _=tokio::signal::ctrl_c()=>{println!("stopped"); ExitCode::from(130)},
        result=replay=>match result {
            Ok(true)=>ExitCode::SUCCESS,
            Ok(false)=>ExitCode::FAILURE,
            Err(_)=>{eprintln!("local transaction failed");ExitCode::FAILURE}
        }
    };
    pool.close().await;
    result
}
