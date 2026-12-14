using System;
using System.Collections.Generic;
using System.Linq;
using System.Text;
using System.Threading.Tasks;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Data;
using System.Windows.Documents;
using System.Windows.Input;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using System.Windows.Navigation;
using System.Windows.Shapes;
using System.IO;
using System.Net;
using System.Net.Sockets;

namespace Launcher
{
    /// <summary>
    /// Interaction logic for MainWindow.xaml
    /// </summary>
    public partial class MainWindow : Window
    {
        private Settings _settings;

        public MainWindow()
        {
            InitializeComponent();
            _settings = new Settings();
            _settings.Load();
            ApplySettings();
        }

        private void ApplySettings()
        {
            LocalTestingBox.IsChecked = _settings.LocalTesting;
            HostBox.Text = _settings.Host;
            PortBox.Text = _settings.Port;
            GameExePathBox.Text = _settings.GameExecutablePath;
            PlayerNameBox.Text = _settings.PlayerName;
        }

        private void LocalTestingChanged(object sender, RoutedEventArgs e)
        {
            if (_settings == null) return;
            _settings.LocalTesting = LocalTestingBox.IsChecked == true;
            _settings.Save();
        }

        // Use the same resolved endpoint for discovery and the actual ENet connection.
        private static (string Address, string Era) QueryEra(string host, ushort port)
        {
            byte[] request = Encoding.ASCII.GetBytes("DPLMP/7 ERA?");
            var addresses = Dns.GetHostAddresses(host);
            for (int attempt = 0; attempt < 3; ++attempt)
            {
                foreach (var address in addresses)
                {
                    try
                    {
                        using var socket = new UdpClient(address.AddressFamily);
                        socket.Client.ReceiveTimeout = 800;
                        socket.Connect(address, port);
                        socket.Send(request, request.Length);
                        IPEndPoint sender = null;
                        var reply = Encoding.ASCII.GetString(socket.Receive(ref sender));
                        if (reply == "DPLMP/7 78" || reply == "DPLMP/7 06")
                            return (address.ToString(), reply.Substring(8));
                    }
                    catch (SocketException) { /* Retry lost queries and alternate addresses. */ }
                }
            }
            throw new TimeoutException("No era response. Check the address, UDP port and server version.");
        }

        private async void PlayButton_Click(object sender, RoutedEventArgs e)
        {
            var gamePath = Settings.Instance.GameExecutablePath;
            if (string.IsNullOrWhiteSpace(gamePath))
            {
                MessageBox.Show("Please locate your game executable path.");
                return;
            }
            if (!File.Exists(gamePath))
            {
                MessageBox.Show("Can't find game executable.");
                return;
            }
            var host = HostBox.Text.Trim();
            var name = PlayerNameBox.Text.Trim();
            if (Uri.CheckHostName(host) == UriHostNameType.Unknown ||
                !ushort.TryParse(PortBox.Text, out var port) || port == 0 ||
                !System.Text.RegularExpressions.Regex.IsMatch(name, @"^[a-zA-Z0-9_. -]{1,32}$"))
            {
                MessageBox.Show("Enter a host, port (1-65535) and name (1-32 letters, digits, spaces, dots, underscores or hyphens).");
                return;
            }
            _settings.Host = host;
            _settings.Port = port.ToString();
            _settings.Save();
            DirectPlayButton.IsEnabled = false;
            DirectPlayButton.Content = "Checking server...";
            try
            {
                var server = await Task.Run(() => QueryEra(host, port));
                var options = new[] { "-host=" + server.Address, "-port=" + port, "-name=" + name, "-era=" + server.Era };
                if (Injector.LaunchAuto(gamePath, options) != InjectionResult.Success)
                    MessageBox.Show("Could not start DPLMP.");
            }
            catch (Exception ex)
            {
                MessageBox.Show(ex.Message, "DPLMP connection failed");
            }
            finally
            {
                DirectPlayButton.Content = "PLAY";
                DirectPlayButton.IsEnabled = true;
            }
        }

        private void Browse_Click(object sender, RoutedEventArgs e)
        {
            var dialog = new Microsoft.Win32.OpenFileDialog { Filter = "Game executable|*.exe" };
            if (dialog.ShowDialog() == true) GameExePathBox.Text = dialog.FileName;
        }

        private void GameExePathBox_TextChanged(object sender, TextChangedEventArgs e)
        {
            if (Settings.Instance == null) return;
            Settings.Instance.GameExecutablePath = GameExePathBox.Text;
            Settings.Instance.Save();
        }

        private void PlayerNameBox_TextChanged(object sender, TextChangedEventArgs e)
        {
            if (Settings.Instance == null) return;
            Settings.Instance.PlayerName = PlayerNameBox.Text;
            Settings.Instance.Save();
        }

        private void DevPlayButton_Click(object sender, RoutedEventArgs e)
        {
            var cmd = new List<string>();

            cmd.Add("-dev");

            if (DevCops.IsChecked == true)
            {
                cmd.Add("-cops");
            }

            if (DevTraffic.IsChecked == true)
            {
                cmd.Add("-traffic");
            }

            if (DevSPLoop.IsChecked == true)
            {
                cmd.Add("-sp");
            }

            if (NowRadioButton.IsChecked == true)
            {
                cmd.Add("-now");
            }

            var gamePath = Settings.Instance.GameExecutablePath;
            if (string.IsNullOrWhiteSpace(gamePath))
            {
                MessageBox.Show("Please locate your game executable path.");
                return;
            }
            if (!File.Exists(gamePath))
            {
                MessageBox.Show("Can't find game executable.");
                return;
            }
            Injector.LaunchAuto(gamePath, cmd);
        }

        private void DevSPLoop_Changed(object sender, RoutedEventArgs e)
        {
            if (DevSPLoop.IsChecked == true)
            {
                ThenRadioButton.IsEnabled = false;
                NowRadioButton.IsEnabled = false;
            }
            else
            {
                ThenRadioButton.IsEnabled = true;
                NowRadioButton.IsEnabled = true;
            }
        }
    }
}
