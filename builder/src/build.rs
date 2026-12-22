//! Downloads the source, runs its scripts/setup.py and installs the game.
use crate::disc;
use std::ffi::OsStr;
use std::fs;
use std::io::{BufRead, BufReader, Write};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};

const SOURCE_URL: &str = "https://github.com/MattSG/midtown-madness-3-recomp.git";
const RESIGN_SAVE: &str = include_str!("../../tools/saves/resign_save.py");
const PYTHON: &str = if cfg!(windows) { "python" } else { "python3" };
const GAME: &str = if cfg!(windows) { "mm3_recomp.exe" } else { "mm3_recomp" };

pub type Emit<'a> = &'a dyn Fn(&str);

/// No spaces: DXC (built for the shader compiler) cannot build under a path with spaces.
pub fn default_install() -> PathBuf {
    let root = if cfg!(windows) {
        PathBuf::from(std::env::var("SystemDrive").unwrap_or("C:".into()) + "\\")
    } else {
        std::env::home_dir().unwrap_or_default()
    };
    root.join("Games").join("MidtownMadness3")
}

/// A program on PATH. Never the current folder or the builder's own, which may be Downloads.
fn which(program: &str) -> Option<PathBuf> {
    let name = format!("{program}{}", std::env::consts::EXE_SUFFIX);
    std::env::split_paths(&std::env::var_os("PATH")?)
        .filter(|dir| dir.is_absolute())
        .map(|dir| dir.join(&name))
        .find(|path| path.is_file())
}

fn command(program: &Path) -> Command {
    #[allow(unused_mut)]
    let mut command = Command::new(program);
    #[cfg(windows)]
    {
        use std::os::windows::process::CommandExt;
        const CREATE_NO_WINDOW: u32 = 0x0800_0000;
        command.creation_flags(CREATE_NO_WINDOW);
    }
    command
}

fn run(command: &mut Command, emit: Emit) -> Result<(), String> {
    let failed = |e: std::io::Error| format!("Could not run the build: {e}");
    let (reader, writer) = std::io::pipe().map_err(failed)?;
    command.stdin(Stdio::null()).stdout(writer.try_clone().map_err(failed)?).stderr(writer);
    let mut child = command.spawn().map_err(failed)?;
    // Our copies of the pipe's write end would keep the read below from ever ending.
    command.stdout(Stdio::null()).stderr(Stdio::null());
    let mut reader = BufReader::new(reader);
    let mut line = Vec::new();
    while reader.read_until(b'\n', &mut line).map_err(failed)? > 0 {
        emit(&String::from_utf8_lossy(&line));
        line.clear();
    }
    let status = child.wait().map_err(failed)?;
    if status.success() { Ok(()) } else { Err(format!("Command failed ({status}). See the build log.")) }
}

fn remove_tree(path: &Path) -> std::io::Result<()> {
    // Git's objects are read-only, which stops Windows deleting them.
    #[cfg(windows)]
    fn unlock(path: &Path) -> std::io::Result<()> {
        for entry in fs::read_dir(path)? {
            let (entry, kind) = entry.and_then(|e| e.file_type().map(|kind| (e, kind)))?;
            let mut permissions = entry.metadata()?.permissions();
            if kind.is_dir() {
                unlock(&entry.path())?;
            } else if !kind.is_symlink() && permissions.readonly() {
                #[allow(clippy::permissions_set_readonly_false)]
                permissions.set_readonly(false);
                fs::set_permissions(entry.path(), permissions)?;
            }
        }
        Ok(())
    }
    if !path.exists() {
        return Ok(());
    }
    #[cfg(windows)]
    unlock(path)?;
    fs::remove_dir_all(path)
}

/// Copies from into to, over what is there.
fn copy_tree(from: &Path, to: &Path) -> std::io::Result<()> {
    fs::create_dir_all(to)?;
    for entry in fs::read_dir(from)? {
        let entry = entry?;
        if entry.path().is_dir() {
            copy_tree(&entry.path(), &to.join(entry.file_name()))?;
        } else {
            fs::copy(entry.path(), to.join(entry.file_name()))?;
        }
    }
    Ok(())
}

/// The playable game: the executable, the libraries beside it and game_files/.
fn install(repo: &Path, exe: &Path, out: &Path) -> std::io::Result<PathBuf> {
    for entry in fs::read_dir(exe.parent().unwrap_or(repo))? {
        let path = entry?.path();
        let name = path.file_name().unwrap_or_default().to_string_lossy().to_lowercase();
        if path == exe || name.ends_with(".dll") || name.ends_with(".so") || name.contains(".so.") {
            fs::copy(&path, out.join(path.file_name().unwrap_or_default()))?;
        }
    }
    let game = out.join("game_files");
    if game.exists() || fs::rename(repo.join("game_files"), &game).is_err() {
        copy_tree(&repo.join("game_files"), &game)?;
    }
    Ok(out.join(GAME))
}

/// Builds into out, by way of out/build-temp, which is removed once the game is installed.
/// A stopped build leaves it there for the next one to continue.
pub fn build(iso: &Path, out: &Path, emit: Emit) -> Result<(PathBuf, disc::Image), String> {
    check_folder(out)?;
    let image = disc::check(iso, emit)?;
    let git = which("git").ok_or("git is required to download the source. Install it and retry.")?;
    let python = which(PYTHON).ok_or("Python 3 is required to build the game. Install it and retry.")?;
    let game = build_with(out, emit, &mut |step| match step {
        Step::Clone(work) => run(
            command(&git)
                .args(["clone", "--depth", "1", "--recurse-submodules", "--shallow-submodules", SOURCE_URL])
                .arg(work)
                .current_dir(out),
            emit,
        ),
        Step::Setup(work) => run(
            command(&python)
                .arg("-u")
                .arg(work.join("scripts/setup.py"))
                .arg("--iso")
                .arg(iso)
                .args(["--renderer", "SDL3_GPU", "--build-dir", "build"])
                .current_dir(work),
            emit,
        ),
    })?;
    Ok((game, image))
}

fn check_folder(out: &Path) -> Result<(), String> {
    if out.to_string_lossy().contains(' ') {
        return Err(format!(
            "Choose an install folder without spaces in its path, such as {}: \
             the shader compiler cannot be built under a path with spaces.",
            default_install().display()
        ));
    }
    Ok(())
}

enum Step<'a> {
    Clone(&'a Path),
    Setup(&'a Path),
}

fn build_with(
    out: &Path,
    emit: Emit,
    step: &mut dyn FnMut(Step) -> Result<(), String>,
) -> Result<PathBuf, String> {
    let failed = |e: std::io::Error| format!("{}: {e}", out.display());
    fs::create_dir_all(out).map_err(failed)?;
    let work = out.join("build-temp");
    if !work.join("scripts/setup.py").is_file() {
        remove_tree(&work).map_err(failed)?;
        emit("Downloading the source...\n");
        step(Step::Clone(&work))?;
    }
    if let Ok(existing) = fs::read(work.join("game_files/default.xbe")) {
        disc::is_supported(&existing)
            .map_err(|_| "Existing game files are incompatible. Move game_files aside and retry.")?;
        emit("Existing game files will be reused.\n");
    }
    emit(&format!("Building in {}...\n", work.join("build").display()));
    step(Step::Setup(&work))?;
    emit(&format!("Installing into {}...\n", out.display()));
    let folder = work.join(if cfg!(windows) { "build/RelWithDebInfo" } else { "build" });
    let game = install(&work, &folder.join(GAME), out).map_err(failed)?;
    remove_tree(&work).map_err(failed)?;
    Ok(game)
}

/// Copies an Xbox save, re-signed, into the game's saves with tools/saves/resign_save.py.
pub fn import_save(source: &OsStr) -> Result<String, String> {
    let python = which(PYTHON).ok_or("Python 3 is required to import a save. Install it and retry.")?;
    let failed = |e: std::io::Error| format!("Could not import the save: {e}");
    let mut child = command(&python)
        .args(["-", "--import"])
        .arg(source)
        .env("PYTHONUTF8", "1")
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .map_err(failed)?;
    if let Some(mut stdin) = child.stdin.take() {
        stdin.write_all(RESIGN_SAVE.as_bytes()).map_err(failed)?;
    }
    let output = child.wait_with_output().map_err(failed)?;
    if output.status.success() {
        return Ok(String::from_utf8_lossy(&output.stdout).into_owned());
    }
    // argparse ends with "<program>: error: <reason>".
    let error = String::from_utf8_lossy(&output.stderr);
    let reason = error.trim().lines().last().unwrap_or("The save could not be imported.");
    Err(reason.split_once("error: ").map_or(reason, |(_, reason)| reason).to_string())
}

pub fn launch(game: &Path, driver: &str) -> std::io::Result<()> {
    let folder = game.parent().unwrap_or(Path::new("."));
    Command::new(game).current_dir(folder).env("RECOMP_SDL_GPU_DRIVER", driver).spawn().map(drop)
}

#[cfg(test)]
mod tests {
    use super::*;

    struct Temp(PathBuf);
    impl Temp {
        fn new(name: &str) -> Self {
            let path = std::env::temp_dir().join(format!("mm3-builder-{}-{name}", std::process::id()));
            fs::create_dir_all(&path).unwrap();
            Temp(path)
        }
    }
    impl Drop for Temp {
        fn drop(&mut self) {
            let _ = remove_tree(&self.0);
        }
    }

    fn write(path: PathBuf) {
        fs::create_dir_all(path.parent().unwrap()).unwrap();
        fs::write(path, "x").unwrap();
    }

    #[test]
    fn downloads_builds_installs_and_cleans_up() {
        let temp = Temp::new("build");
        let out = temp.0.join("MidtownMadness3");
        let mut steps = 0;
        let game = build_with(&out, &|_| (), &mut |step| {
            steps += 1;
            match step {
                Step::Clone(work) => {
                    write(work.join("scripts/setup.py"));
                    let object = work.join(".git/object");
                    write(object.clone());
                    let mut permissions = fs::metadata(&object).unwrap().permissions();
                    permissions.set_readonly(true); // as git leaves them
                    fs::set_permissions(object, permissions).unwrap();
                }
                Step::Setup(work) => {
                    let folder = work.join(if cfg!(windows) { "build/RelWithDebInfo" } else { "build" });
                    for name in [GAME, "SDL3.dll", "libSDL3.so.0", "other_tool.exe"] {
                        write(folder.join(name));
                    }
                    write(work.join("game_files/dsp/gp.p.bin"));
                }
            }
            Ok(())
        })
        .unwrap();
        assert_eq!((steps, &game), (2, &out.join(GAME)));
        for present in [GAME, "SDL3.dll", "libSDL3.so.0", "game_files/dsp/gp.p.bin"] {
            assert!(out.join(present).is_file(), "{present}");
        }
        assert!(!out.join("other_tool.exe").exists());
        assert!(!out.join("build-temp").exists());
    }

    #[test]
    fn a_stopped_build_continues_without_downloading_again() {
        let temp = Temp::new("resume");
        write(temp.0.join("build-temp/scripts/setup.py"));
        let stopped = build_with(&temp.0, &|_| (), &mut |step| match step {
            Step::Clone(_) => panic!("downloaded again"),
            Step::Setup(_) => Err("stopped".into()),
        });
        assert_eq!(stopped.unwrap_err(), "stopped");
        assert!(temp.0.join("build-temp/scripts/setup.py").is_file());
    }

    #[test]
    fn folders_with_spaces_are_refused() {
        assert!(check_folder(Path::new("/Midtown Madness 3")).unwrap_err().contains("without spaces"));
        assert!(check_folder(&default_install()).is_ok());
    }

    #[test]
    fn commands_stream_both_outputs_and_report_failure() {
        let python = which(PYTHON).expect("python");
        let log = std::cell::RefCell::new(String::new());
        let code = "import sys; print('out', flush=True); print('err', file=sys.stderr); sys.exit(3)";
        let result = run(command(&python).args(["-c", code]), &|line| log.borrow_mut().push_str(line));
        assert!(result.unwrap_err().contains('3'));
        assert_eq!(log.borrow().split_whitespace().collect::<Vec<_>>(), ["out", "err"]);
    }

    #[test]
    fn saves_are_imported_by_the_embedded_script() {
        let temp = Temp::new("saves");
        let error = import_save(temp.0.as_os_str()).unwrap_err();
        assert!(error.starts_with("no Midtown Madness 3 saves"), "{error}");
    }
}
