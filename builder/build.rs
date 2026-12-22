//! Windows version metadata. SignPath only signs an executable whose product name and
//! version match .signpath/artifact-configuration.xml; the release workflow sets the version.
fn main() {
    println!("cargo::rerun-if-env-changed=MM3_BUILDER_VERSION");
    if std::env::var("CARGO_CFG_TARGET_OS").as_deref() != Ok("windows") {
        return;
    }
    let version = std::env::var("MM3_BUILDER_VERSION").unwrap_or_else(|_| "0.0.0.0".into());
    let mut parts = version.split('.').map(|n| n.parse::<u16>().expect("numeric MM3_BUILDER_VERSION"));
    let packed = (0..4).fold(0, |v, _| v << 16 | u64::from(parts.next().unwrap_or(0)));
    winresource::WindowsResource::new()
        .set_version_info(winresource::VersionInfo::FILEVERSION, packed)
        .set_version_info(winresource::VersionInfo::PRODUCTVERSION, packed)
        .set("FileVersion", &version)
        .set("ProductVersion", &version)
        .set("ProductName", "midtown-madness-3-recomp")
        .set("FileDescription", "Midtown Madness 3 recompilation builder")
        .set("CompanyName", "MattSG")
        .set("LegalCopyright", "GPL-3.0-only")
        .set("OriginalFilename", "mm3-builder-windows.exe")
        .compile()
        .expect("version resource");
}
