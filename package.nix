{
  lib,
  stdenv,
  cmake,
  ninja,
  pkg-config,
  ffmpeg,
  qt6,
  makeDesktopItem,
  copyDesktopItems,
  symlinkJoin,
  egl-wayland,
  egl-gbm,
  egl-x11,
  widevine-cdm,
}:

let
  # Google's Widevine CDM (the unfree widevine-cdm package); the app loads it natively for DRM tracks.
  widevineCdmArch = if stdenv.hostPlatform.isAarch64 then "linux_arm64" else "linux_x64";
  widevineCdmLib = "${widevine-cdm}/share/google/chrome/WidevineCdm/_platform_specific/${widevineCdmArch}/libwidevinecdm.so";

  # NVIDIA's EGL platforms without egl-wayland2: 1.0.2 leaks host memory on every presented frame when explicit
  # sync is in use (~1 GB an hour for a window repainting at 200 Hz on Hyprland, measured with driver 615.71);
  # egl-wayland 1.x keeps explicit sync and doesn't leak. Only NVIDIA's libEGL reads this; Mesa ignores it.
  eglPlatforms = symlinkJoin {
    name = "soundcloud-rpc-egl-platforms";
    paths = [
      egl-wayland
      egl-gbm
      egl-x11
    ];
  };
in

stdenv.mkDerivation {
  pname = "soundcloud-rpc";
  version = "2.0.0";

  src = lib.fileset.toSource {
    root = ./.;
    fileset = lib.fileset.unions [
      ./CMakeLists.txt
      ./src
      ./qml
      ./soundcloud.png
      ./logo.png
      ./logo-dark.png
    ];
  };

  nativeBuildInputs = [
    cmake
    ninja
    pkg-config
    qt6.wrapQtAppsHook
    copyDesktopItems
  ];

  buildInputs = [
    qt6.qtbase
    qt6.qtdeclarative
    qt6.qtmultimedia # QMediaPlayer with the FFmpeg backend (HLS, QAudioBufferOutput for the visualiser)
    qt6.qtwebengine # only for the one-time sign-in window
    qt6.qtwayland
    qt6.qtsvg
    qt6.qtshadertools # qsb: the idle themes' shaders are compiled at build time
    ffmpeg # demuxing the encrypted HLS/fMP4 and decoding AAC on the native DRM path
    widevine-cdm # the CDM loaded at run time for DRM-protected tracks
  ];

  qtWrapperArgs = [
    "--set-default"
    "__EGL_EXTERNAL_PLATFORM_CONFIG_DIRS"
    "${eglPlatforms}/share/egl/egl_external_platform.d"
    "--set-default"
    "SOUNDCLOUD_RPC_WIDEVINE_CDM"
    widevineCdmLib
  ];

  desktopItems = [
    (makeDesktopItem {
      name = "soundcloud-rpc";
      desktopName = "SoundCloud Desktop";
      genericName = "Music Player";
      comment = "SoundCloud Desktop Player with Discord RPC and MPRIS Integration";
      exec = "soundcloud-rpc %U";
      icon = "soundcloud-rpc";
      terminal = false;
      type = "Application";
      categories = [
        "AudioVideo"
        "Audio"
        "Player"
        "Music"
      ];
      startupWMClass = "soundcloud-rpc";
      keywords = [
        "SoundCloud"
        "Music"
        "Player"
        "RPC"
        "Discord"
        "MPRIS"
      ];
    })
  ];

  postInstall = ''
    # hicolor's own index.theme only lists sizes up to 512x512 (then "scalable"); an icon dropped into
    # 1024x1024/apps sits outside every declared directory, so anything that looks the icon up through the
    # icon theme (app launchers) silently finds nothing, even though the file exists on disk. The 1024px
    # source is kept, just filed under the largest size hicolor actually advertises.
    install -Dm644 $src/soundcloud.png \
      $out/share/icons/hicolor/512x512/apps/soundcloud-rpc.png
  '';

  meta = {
    description = "SoundCloud Desktop Player with Discord RPC and MPRIS Integration";
    homepage = "https://github.com/Bebra-1337/soundcloud-rpc";
    license = lib.licenses.mit;
    mainProgram = "soundcloud-rpc";
    platforms = lib.platforms.linux;
  };
}
