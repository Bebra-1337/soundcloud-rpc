# Dev shell for non-flake users: `nix-shell`
# Uses the same nixpkgs revision as flake.lock so both entry points stay in sync.
let
  lock = builtins.fromJSON (builtins.readFile ./flake.lock);
  locked = lock.nodes.nixpkgs.locked;
  nixpkgs = builtins.fetchTarball {
    url = "https://github.com/${locked.owner}/${locked.repo}/archive/${locked.rev}.tar.gz";
    sha256 = locked.narHash;
  };
  pkgs = import nixpkgs {
    config.allowUnfreePredicate = pkg: builtins.elem (pkg.pname or pkg.name or "") [ "widevine-cdm" ];
  };
  arch = if pkgs.stdenv.hostPlatform.isAarch64 then "linux_arm64" else "linux_x64";
in
pkgs.mkShell {
  inputsFrom = [ (pkgs.callPackage ./package.nix { }) ];
  packages = with pkgs; [ clang-tools gdb ];
  shellHook = ''
    export SOUNDCLOUD_RPC_WIDEVINE_CDM="${pkgs.widevine-cdm}/share/google/chrome/WidevineCdm/_platform_specific/${arch}/libwidevinecdm.so"
    echo "SoundCloud RPC dev shell — build: cmake -B build -G Ninja && cmake --build build"
  '';
}
