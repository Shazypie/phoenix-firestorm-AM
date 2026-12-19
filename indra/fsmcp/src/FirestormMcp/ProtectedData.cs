using System.Text.RegularExpressions;

namespace FirestormMcp;

/// Keeps credentials, and the settings that guard this server, away from agents.
public static partial class ProtectedData
{
    [GeneratedRegex("^FSMCP|token|password|passwd|secret|api_?key|hash|login|credential|username|^leap", RegexOptions.IgnoreCase)]
    private static partial Regex Hidden();

    // Changing these could redirect credentials or run another program.
    [GeneratedRegex("url|uri|endpoint|proxy|socks|command|path|dir$|directory|folder|update|certificate|ssl", RegexOptions.IgnoreCase)]
    private static partial Regex Locked();

    [GeneratedRegex(@"(?i)(/cap/|/agent/)[0-9a-f-]{36}")] private static partial Regex Capability();
    [GeneratedRegex(@"(?i)\b([\w-]*(?:token|password|passwd|secret|api_?key|hash|session_?id|authorization)[\w-]*""?\s*(?:[:=]|is set to:)\s*)(?:bearer\s+)?\S+")]
    private static partial Regex Assignment();

    public static void CheckReadable(string setting)
    {
        if (Hidden().IsMatch(setting)) throw new ViewerException($"{setting} is protected.");
    }

    public static void CheckWritable(string setting)
    {
        CheckReadable(setting);
        if (Locked().IsMatch(setting)) throw new ViewerException($"{setting} can only be changed in Firestorm.");
    }

    public static string Redact(string line) =>
        Assignment().Replace(Capability().Replace(line, "$1[hidden]"), "$1[hidden]");
}
