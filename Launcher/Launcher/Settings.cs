using System;
using System.Collections.Generic;
using System.Linq;
using System.Text;
using System.Threading.Tasks;
using System.IO;
using Launcher.Ini;

namespace Launcher
{
    public class Settings
    {
        public static Settings Instance { get; private set; }
        private IniFile _ini = new();
        public bool LocalTesting
        {
            get => _ini.GetProperty("General", "LocalTesting", "0") == "1";
            set => _ini.SetProperty("General", "LocalTesting", value ? "1" : "0");
        }

        public string Host
        {
            get => _ini.GetProperty("Connection", "Host", "127.0.0.1");
            set => _ini.SetProperty("Connection", "Host", value);
        }
        public string Port
        {
            get => _ini.GetProperty("Connection", "Port", "7126");
            set => _ini.SetProperty("Connection", "Port", value);
        }
        public string PlayerName
        {
            get
            {
                return _ini.GetProperty("General", "PlayerName", "Unnamed");
            }
            set
            {
                _ini.SetProperty("General", "PlayerName", value);
            }
        }

        public string GameExecutablePath
        {
            get
            {
                return _ini.GetProperty("Paths", "GameExecutable", "");
            }
            set
            {
                _ini.SetProperty("Paths", "GameExecutable", value);
            }
        }

        public Settings()
        {
            Instance = this;
        }

        private string GetSettingsPath() 
        {
            return Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.MyDocuments), Constants.UserDirectory, Constants.SettingsFile);
        }

        public void Load()
        {
            var path = GetSettingsPath();
            if (!File.Exists(path)) return;
            _ini.Read(path);
        }

        public void Save()
        {
            var path = GetSettingsPath();
            Directory.CreateDirectory(Path.GetDirectoryName(path));
            _ini.Write(path);
        }
    }
}
