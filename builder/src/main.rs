//! Builds Midtown Madness 3 from your own disc in a small desktop window.
#![cfg_attr(windows, windows_subsystem = "windows")]

mod build;
mod disc;

use eframe::egui;
use std::path::{Path, PathBuf};
use std::sync::mpsc::{Receiver, Sender, channel};

/// Label and SDL_GPU driver.
const GRAPHICS: &[(&str, &str)] =
    if cfg!(windows) { &[("Direct3D 12", "direct3d12"), ("Vulkan", "vulkan")] } else { &[("Vulkan", "vulkan")] };
const SMALL: egui::Vec2 = egui::vec2(620.0, 380.0);
const LARGE: egui::Vec2 = egui::vec2(620.0, 620.0);

enum Event {
    Log(String),
    Checked(disc::Image),
    Built(PathBuf, disc::Image),
    Failed(String),
}

struct Builder {
    iso: String,
    out: String,
    graphics: usize,
    status: String,
    log: String,
    show_log: bool,
    busy: bool,
    game: Option<PathBuf>,
    events: (Sender<Event>, Receiver<Event>),
}

impl Default for Builder {
    fn default() -> Self {
        Self {
            iso: String::new(),
            out: build::default_install().display().to_string(),
            graphics: 0,
            status: "Ready".into(),
            log: "Select your own Xbox disc image. The image SHA-1 and game code will be checked before building.\n"
                .into(),
            show_log: false,
            busy: false,
            game: None,
            events: channel(),
        }
    }
}

/// A typed path: ~ is the home folder, and a relative one becomes absolute.
fn typed_path(text: &str) -> PathBuf {
    let path = match (text.strip_prefix('~'), std::env::home_dir()) {
        (Some(rest), Some(home)) if rest.is_empty() || rest.starts_with(['/', '\\']) => {
            home.join(rest.trim_start_matches(['/', '\\']))
        }
        _ => PathBuf::from(text),
    };
    std::path::absolute(&path).unwrap_or(path)
}

impl Builder {
    fn start(&mut self, ctx: &egui::Context, check_only: bool) {
        let iso = typed_path(self.iso.trim());
        if self.iso.trim().is_empty() || !iso.is_file() {
            self.status = "Choose an existing disc image first.".into();
            return;
        }
        let out = match self.out.trim() {
            "" => build::default_install(),
            text => typed_path(text),
        };
        self.busy = true;
        self.game = None;
        self.status = if check_only { "Checking disc..." } else { "Checking disc and building..." }.into();
        let (sender, ctx) = (self.events.0.clone(), ctx.clone());
        std::thread::spawn(move || {
            let send = |event| {
                let _ = sender.send(event);
                ctx.request_repaint();
            };
            let emit = |line: &str| send(Event::Log(line.into()));
            let result = if check_only {
                disc::check(&iso, &emit).map(Event::Checked)
            } else {
                build::build(&iso, &out, &emit).map(|(game, image)| Event::Built(game, image))
            };
            send(result.unwrap_or_else(Event::Failed));
        });
    }

    fn handle(&mut self, event: Event) {
        self.busy &= matches!(event, Event::Log(_));
        match event {
            Event::Log(line) => self.log += &line,
            Event::Checked(image) => {
                let known = if image.tested.is_some() { "matches tested image" } else { "not in tested list" };
                self.status = format!("SHA-1: {} ({known}). Game code matches.", image.sha1);
            }
            Event::Built(game, image) => {
                self.log += &format!("\nBuild complete: {}\n", game.display());
                self.status = if image.tested.is_some() {
                    "Build complete. Ready to launch."
                } else {
                    "Build complete. Disc code matches; image SHA-1 is not in the tested list."
                }
                .into();
                self.game = Some(game);
            }
            Event::Failed(error) => {
                self.log += &format!("\nStopped: {error}\nBuild again to continue from where it stopped.\n");
                self.status = format!("Check or build failed: {error}");
            }
        }
    }

    fn import_save(&mut self) {
        let title = "Select the Xbox save: UDATA, its 4d53002a folder, or one save folder";
        let Some(source) = rfd::FileDialog::new().set_title(title).pick_folder() else { return };
        self.status = match build::import_save(source.as_os_str()) {
            Ok(report) => {
                self.log += &format!("Imported:\n{report}");
                "Save imported. The log lists what was signed.".into()
            }
            Err(error) => format!("Import save: {error}"),
        };
    }

    fn path_row(ui: &mut egui::Ui, label: &str, text: &mut String, pick: impl FnOnce() -> Option<PathBuf>) {
        let label = ui.label(label);
        ui.horizontal(|ui| {
            let width = ui.available_width() - 90.0;
            ui.add(egui::TextEdit::singleline(text).desired_width(width)).labelled_by(label.id);
            if ui.button("Browse...").clicked()
                && let Some(path) = pick()
            {
                *text = path.display().to_string();
            }
        });
        ui.add_space(8.0);
    }

    fn form(&mut self, ui: &mut egui::Ui) {
        ui.add_enabled_ui(!self.busy, |ui| {
            Self::path_row(ui, "Disc image", &mut self.iso, || {
                rfd::FileDialog::new()
                    .set_title("Select your Midtown Madness 3 disc image")
                    .add_filter("Disc images", &["iso", "xiso"])
                    .add_filter("All files", &["*"])
                    .pick_file()
            });
            Self::path_row(ui, "Install folder", &mut self.out, || {
                rfd::FileDialog::new().set_title("Folder to install the game in").pick_folder()
            });
            let label = ui.label("Graphics");
            egui::ComboBox::from_id_salt("graphics")
                .width(ui.available_width())
                .show_index(ui, &mut self.graphics, GRAPHICS.len(), |i| GRAPHICS[i].0)
                .labelled_by(label.id);
        });
        ui.add_space(14.0);
        ui.horizontal(|ui| {
            let ctx = ui.ctx().clone();
            if ui.add_enabled(!self.busy, egui::Button::new("Check SHA")).clicked() {
                self.start(&ctx, true);
            }
            if ui.add_enabled(!self.busy, egui::Button::new("Build")).clicked() {
                self.start(&ctx, false);
            }
            if ui.add_enabled(self.game.is_some(), egui::Button::new("Launch game")).clicked()
                && let Some(Err(error)) = self.game.as_deref().map(|g| build::launch(g, GRAPHICS[self.graphics].1))
            {
                self.status = format!("Could not launch: {error}");
            }
            if ui.add_enabled(!self.busy, egui::Button::new("Import save...")).clicked() {
                self.import_save();
            }
            if ui.button(if self.show_log { "Hide log" } else { "Show log" }).clicked() {
                self.show_log = !self.show_log;
                let size = if self.show_log { LARGE } else { SMALL };
                ctx.send_viewport_cmd(egui::ViewportCommand::InnerSize(size));
            }
            if self.busy {
                ui.spinner();
            }
        });
        ui.add_space(8.0);
        ui.label(&self.status);
    }
}

impl eframe::App for Builder {
    fn ui(&mut self, ui: &mut egui::Ui, _frame: &mut eframe::Frame) {
        while let Ok(event) = self.events.1.try_recv() {
            self.handle(event);
        }
        if self.busy && ui.input(|input| input.viewport().close_requested()) {
            ui.ctx().send_viewport_cmd(egui::ViewportCommand::CancelClose);
            self.status = "Please wait for the build to finish before closing.".into();
        }
        egui::CentralPanel::default().frame(egui::Frame::central_panel(ui.style()).inner_margin(24.0)).show(ui, |ui| {
            ui.heading("Midtown Madness 3");
            ui.weak("Build from your own Xbox disc image");
            ui.add_space(12.0);
            self.form(ui);
            if self.show_log {
                ui.add_space(8.0);
                egui::ScrollArea::vertical().stick_to_bottom(true).auto_shrink(false).show(ui, |ui| {
                    ui.add(egui::Label::new(egui::RichText::new(&self.log).monospace().size(12.0)).wrap());
                });
            }
        });
    }
}

fn main() -> eframe::Result {
    // Release smoke test: the executable starts, and accepts a disc if one is given.
    if std::env::args().any(|arg| arg == "--self-test") {
        let disc = std::env::var_os("MM3_TEST_ISO");
        let failed = disc.is_some_and(|iso| disc::check(Path::new(&iso), &|_| ()).is_err());
        std::process::exit(failed.into());
    }
    let options = eframe::NativeOptions {
        viewport: egui::ViewportBuilder::default().with_inner_size(SMALL).with_min_inner_size([580.0, 380.0]),
        ..Default::default()
    };
    eframe::run_native("Midtown Madness 3", options, Box::new(|_| Ok(Box::<Builder>::default())))
}

#[cfg(test)]
mod tests {
    use super::*;

    fn image(tested: Option<&'static str>) -> disc::Image {
        disc::Image { sha1: "abc".into(), tested }
    }

    #[test]
    fn window_follows_success_and_failure() {
        let mut window = Builder { busy: true, ..Default::default() };
        window.handle(Event::Log("line\n".into()));
        assert!(window.busy && window.log.ends_with("line\n"));
        window.handle(Event::Checked(image(Some("known"))));
        assert!(!window.busy && window.game.is_none());
        assert!(window.status.contains("abc") && window.status.contains("matches tested image"));
        window.handle(Event::Built("game".into(), image(None)));
        assert!(window.game.is_some() && window.status.contains("not in the tested list"));
        window.handle(Event::Failed("bad disc".into()));
        assert!(window.status.contains("failed: bad disc"));
    }

    #[test]
    fn typed_paths_become_absolute() {
        assert_eq!(typed_path("~"), std::env::home_dir().unwrap());
        assert_eq!(typed_path("~/Games"), std::env::home_dir().unwrap().join("Games"));
        assert!(typed_path("disc.iso").is_absolute());
    }
}
