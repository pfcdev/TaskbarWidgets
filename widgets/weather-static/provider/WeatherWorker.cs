using System.Net.Http.Json;
using System.Text.Encodings.Web;
using System.Text.Json;
using System.Text.Json.Serialization;
using TaskbarWidgets.Loader.Core;

namespace TaskbarWidgets.Loader;

internal static class WeatherWorker
{
    private const string DefaultCity = "Istanbul";
    private const string WidgetId = "weather-static";
    private static readonly TimeSpan RefreshInterval = TimeSpan.FromMinutes(15);
    private static readonly TimeSpan SettingsPollInterval = TimeSpan.FromSeconds(3);
    private static readonly string AppDirectory = AppPaths.AppDirectory;
    private static readonly string LogsDirectory = Path.Combine(AppDirectory, "Logs");
    private static readonly string LogPath = Path.Combine(LogsDirectory, "loader.log");
    private static readonly string WidgetSettingsPath = Path.Combine(AppDirectory, "config.json");
    private static readonly WidgetStateStore StateStore = new();
    private static readonly HttpClient Http = new()
    {
        Timeout = TimeSpan.FromSeconds(12)
    };

    public static async Task RunAsync(CancellationToken cancellationToken)
    {
        Directory.CreateDirectory(AppDirectory);
        Directory.CreateDirectory(LogsDirectory);

        var cache = new Dictionary<string, WeatherResult>(StringComparer.OrdinalIgnoreCase);
        var published = new Dictionary<string, WeatherResult>(StringComparer.OrdinalIgnoreCase);

        while (!cancellationToken.IsCancellationRequested)
        {
            var instances = ReadConfiguredCities(WidgetSettingsPath);
            var cities = instances.Select(instance => instance.City).ToHashSet(StringComparer.OrdinalIgnoreCase);
            var now = DateTimeOffset.UtcNow;
            foreach (var city in cache.Keys.Where(city => !cities.Contains(city)).ToArray()) cache.Remove(city);
            foreach (var id in published.Keys.Where(id => instances.All(instance =>
                         !string.Equals(instance.Id, id, StringComparison.OrdinalIgnoreCase))).ToArray()) published.Remove(id);

            // A city only needs one forecast even when several instances display it.
            var refreshes = cities
                .Where(city => !cache.TryGetValue(city, out var result) || result.RefreshAt <= now)
                .Select(async city => (City: city, Result: await RefreshAsync(city, cancellationToken)));
            foreach (var (city, result) in await Task.WhenAll(refreshes)) cache[city] = result;

            foreach (var instance in instances)
            {
                var result = cache[instance.City];
                if (published.TryGetValue(instance.Id, out var previous) && ReferenceEquals(previous, result))
                {
                    continue;
                }
                StateStore.Write(WidgetId, result.Snapshot, result.Error is null ? "ok" : "error",
                    result.Error, instance.Id);
                published[instance.Id] = result;
            }

            await Task.Delay(SettingsPollInterval, cancellationToken);
        }
    }

    private static async Task<WeatherResult> RefreshAsync(string city, CancellationToken cancellationToken)
    {
        try
        {
            var snapshot = await GetWeatherByCityAsync(city, cancellationToken);
            return new WeatherResult(snapshot, DateTimeOffset.UtcNow + RefreshInterval, null);
        }
        catch (Exception ex) when (!cancellationToken.IsCancellationRequested)
        {
            Log($"Weather update failed for {city}: {ex.Message}");
            return new WeatherResult(new WeatherSnapshot { RequestedCity = city },
                DateTimeOffset.UtcNow.AddMinutes(2), ex.Message);
        }
    }

    internal static IReadOnlyList<(string Id, string City)> ReadConfiguredCities(string path)
    {
        try
        {
            using var file = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
            var config = JsonSerializer.Deserialize<WidgetConfiguration>(file, WidgetConfiguration.JsonOptions());
            config?.Normalize();
            return config?.Widgets
                .Where(widget => widget.Enabled && string.Equals(widget.WidgetId, WidgetId, StringComparison.OrdinalIgnoreCase))
                .Where(widget => WidgetConfiguration.IsSafeInstanceId(widget.InstanceId))
                .Select(widget => (widget.InstanceId, ReadCity(widget)))
                .ToArray() ?? [];
        }
        catch (IOException)
        {
            return [];
        }
        catch (JsonException)
        {
            return [];
        }
    }

    private static string ReadCity(WidgetInstanceConfiguration widget) =>
        widget.Settings["city"] is System.Text.Json.Nodes.JsonValue value &&
        value.TryGetValue<string>(out var city) && !string.IsNullOrWhiteSpace(city)
            ? city.Trim()
            : DefaultCity;

    private sealed record WeatherResult(WeatherSnapshot Snapshot, DateTimeOffset RefreshAt, string? Error);

    private static async Task<WeatherSnapshot> GetWeatherByCityAsync(
        string city,
        CancellationToken cancellationToken)
    {
        var geoUrl = WeatherLocationQuery.Build(city);

        var geo = await Http.GetFromJsonAsync<GeoResponse>(
            geoUrl,
            JsonOptions(),
            cancellationToken);
        var location = geo?.Results?.FirstOrDefault() ??
                       throw new InvalidOperationException($"City not found: {city}");

        var weatherUrl =
            "https://api.open-meteo.com/v1/forecast" +
            $"?latitude={location.Latitude.ToString(System.Globalization.CultureInfo.InvariantCulture)}" +
            $"&longitude={location.Longitude.ToString(System.Globalization.CultureInfo.InvariantCulture)}" +
            "&current=temperature_2m,apparent_temperature,relative_humidity_2m,weather_code,wind_speed_10m" +
            "&daily=weather_code,temperature_2m_max,temperature_2m_min" +
            "&forecast_days=7&timezone=auto&temperature_unit=celsius";

        var weather = await Http.GetFromJsonAsync<OpenMeteoResponse>(
            weatherUrl,
            JsonOptions(),
            cancellationToken) ??
                      throw new InvalidOperationException("The weather service returned no data.");

        var current = weather.Current ??
                      throw new InvalidOperationException("The weather service returned no current conditions.");

        return new WeatherSnapshot
        {
            Loaded = true,
            RequestedCity = city,
            UpdatedAtUnix = DateTimeOffset.UtcNow.ToUnixTimeSeconds(),
            Location = FormatLocation(location.Name, location.Admin1 ?? location.Country),
            Latitude = location.Latitude,
            Longitude = location.Longitude,
            Temperature = current.Temperature,
            ApparentTemperature = current.ApparentTemperature,
            Humidity = current.Humidity,
            WeatherCode = current.WeatherCode,
            WindSpeed = current.WindSpeed,
            Days = BuildDays(weather.Daily)
        };
    }

    internal static string FormatLocation(string city, string? region) =>
        string.IsNullOrWhiteSpace(region) || string.Equals(city, region, StringComparison.OrdinalIgnoreCase)
            ? city
            : $"{city}, {region}";

    private static List<WeatherDay> BuildDays(DailyWeather? daily)
    {
        var days = new List<WeatherDay>();
        if (daily?.Time is null ||
            daily.WeatherCode is null ||
            daily.TemperatureMax is null ||
            daily.TemperatureMin is null)
        {
            return days;
        }

        var count = new[]
        {
            daily.Time.Length,
            daily.WeatherCode.Length,
            daily.TemperatureMax.Length,
            daily.TemperatureMin.Length
        }.Min();

        for (var i = 0; i < Math.Min(7, count); i++)
        {
            var label = DateTime.TryParse(daily.Time[i], out var date)
                ? WeatherDayLabel.Format(date, isToday: i == 0)
                : i == 0
                    ? "Today"
                    : daily.Time[i];

            days.Add(new WeatherDay
            {
                Label = label,
                WeatherCode = daily.WeatherCode[i],
                Max = daily.TemperatureMax[i],
                Min = daily.TemperatureMin[i]
            });
        }

        return days;
    }

    private static JsonSerializerOptions JsonOptions() => new()
    {
        Encoder = JavaScriptEncoder.UnsafeRelaxedJsonEscaping,
        PropertyNamingPolicy = JsonNamingPolicy.CamelCase,
        WriteIndented = true
    };

    private static void Log(string message)
    {
        try
        {
            Directory.CreateDirectory(LogsDirectory);
            File.AppendAllText(
                LogPath,
                $"{DateTimeOffset.Now:O} [loader] {message}{Environment.NewLine}");
        }
        catch
        {
            // Logging must never break the loader.
        }
    }

    private sealed class GeoResponse
    {
        [JsonPropertyName("results")]
        public GeoLocation[]? Results { get; set; }
    }

    private sealed class GeoLocation
    {
        [JsonPropertyName("name")]
        public string Name { get; set; } = "";

        [JsonPropertyName("admin1")]
        public string? Admin1 { get; set; }

        [JsonPropertyName("country")]
        public string Country { get; set; } = "";

        [JsonPropertyName("latitude")]
        public double Latitude { get; set; }

        [JsonPropertyName("longitude")]
        public double Longitude { get; set; }
    }

    private sealed class OpenMeteoResponse
    {
        [JsonPropertyName("current")]
        public CurrentWeather? Current { get; set; }

        [JsonPropertyName("daily")]
        public DailyWeather? Daily { get; set; }
    }

    private sealed class CurrentWeather
    {
        [JsonPropertyName("temperature_2m")]
        public double Temperature { get; set; }

        [JsonPropertyName("apparent_temperature")]
        public double ApparentTemperature { get; set; }

        [JsonPropertyName("relative_humidity_2m")]
        public double Humidity { get; set; }

        [JsonPropertyName("weather_code")]
        public int WeatherCode { get; set; }

        [JsonPropertyName("wind_speed_10m")]
        public double WindSpeed { get; set; }
    }

    private sealed class DailyWeather
    {
        [JsonPropertyName("time")]
        public string[]? Time { get; set; }

        [JsonPropertyName("weather_code")]
        public int[]? WeatherCode { get; set; }

        [JsonPropertyName("temperature_2m_max")]
        public double[]? TemperatureMax { get; set; }

        [JsonPropertyName("temperature_2m_min")]
        public double[]? TemperatureMin { get; set; }
    }

    private sealed class WeatherSnapshot
    {
        public bool Loaded { get; set; }
        public string RequestedCity { get; set; } = "";
        public long UpdatedAtUnix { get; set; }
        public string Location { get; set; } = "";
        public double Latitude { get; set; }
        public double Longitude { get; set; }
        public double Temperature { get; set; }
        public double ApparentTemperature { get; set; }
        public double Humidity { get; set; }
        public int WeatherCode { get; set; }
        public double WindSpeed { get; set; }
        public List<WeatherDay> Days { get; set; } = [];
    }

    private sealed class WeatherDay
    {
        public string Label { get; set; } = "";
        public int WeatherCode { get; set; }
        public double Max { get; set; }
        public double Min { get; set; }
    }
}
