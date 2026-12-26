//! Windows cross-build adapter. Compile once as jkc-cc.exe, copy to jkc-ar.exe.
use std::{
    env,
    process::{Command, ExitCode},
};
fn main() -> ExitCode {
    let archive = env::current_exe().unwrap().file_stem().unwrap() == "jkc-ar";
    let mut child = Command::new(env::var_os("JKC_ZIG").expect("JKC_ZIG"));
    if archive {
        child.arg("ar");
    } else {
        child.args(["cc", "-target", "x86_64-linux-gnu.2.35"]);
    }
    if child
        .args(
            env::args_os()
                .skip(1)
                .filter(|s| !s.to_string_lossy().starts_with("--target=")),
        )
        .status()
        .unwrap()
        .success()
    {
        ExitCode::SUCCESS
    } else {
        ExitCode::FAILURE
    }
}
