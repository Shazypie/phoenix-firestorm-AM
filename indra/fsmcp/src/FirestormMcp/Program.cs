using FirestormMcp;

// stdout belongs to LEAP, so anything that prints must go to stderr (the viewer logs it).
var leapOut = Console.OpenStandardOutput();
Console.SetOut(Console.Error);

var viewer = new LeapBridge(Console.OpenStandardInput(), leapOut);
await viewer.StartAsync();
var settings = await viewer.RequestAsync("FSMCP", "getConfig");
var config = new ViewerConfig(settings["port"].AsInteger(), settings["token"].AsString(), settings["log_path"].AsString());

await using var app = ServerApp.Build(viewer, config);
try
{
    await app.StartAsync();
}
catch (IOException e)
{
    await viewer.RequestAsync("FSMCP", "serverStatus", new() { ["running"] = false, ["message"] = e.Message });
    return 1;
}
await viewer.RequestAsync("FSMCP", "serverStatus", new() { ["running"] = true, ["message"] = app.Urls.First() + "/mcp" });
_ = AppInstaller.RunAsync(viewer, config);
await viewer.Closed;
await app.StopAsync();
return 0;
