# programs.blxshell: the shell, its fonts, and its own Qt platform theme for
# Settings → Theme → Apps (the GTK theme it writes itself).
self:
{ config, lib, pkgs, ... }:

let
  cfg = config.programs.blxshell;
  inherit (lib) mkDefault mkEnableOption mkIf mkMerge mkOption types;
  system = pkgs.stdenv.hostPlatform.system;
in {
  options.programs.blxshell = {
    enable = mkEnableOption "blxshell";
    package = mkOption {
      type = types.package;
      default = self.packages.${system}.default;
      defaultText = lib.literalExpression "blxshell.packages.\${system}.default";
    };
    fonts = mkOption { type = types.bool; default = true; };
    appTheming = mkOption { type = types.bool; default = true; };
  };

  config = mkIf cfg.enable (mkMerge [
    {
      environment.systemPackages = [ cfg.package ];
      fonts.packages = mkIf cfg.fonts [ self.packages.${system}.blxshell-custom-fonts ];
    }
    (mkIf cfg.appTheming {
      environment.sessionVariables = {
        QT_QPA_PLATFORMTHEME = mkDefault "blxshell";
        QT_PLUGIN_PATH = [ "${cfg.package}/lib/qt-6/plugins" ];
      };
    })
  ]);
}
