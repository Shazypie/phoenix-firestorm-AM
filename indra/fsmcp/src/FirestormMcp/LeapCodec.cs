using System.Globalization;
using System.Text;
using LibreMetaverse.StructuredData;

namespace FirestormMcp;

/// LEAP framing: "length:body". The viewer sends binary LLSD and accepts only notation LLSD.
public static class LeapCodec
{
    private const int MaxFrame = 256 * 1024 * 1024;

    public static byte[] Encode(string pump, OSD data)
    {
        using var body = new MemoryStream();
        Write(body, new OSDMap { ["pump"] = pump, ["data"] = data });
        return [.. Encoding.ASCII.GetBytes($"{body.Length}:"), .. body.ToArray()];
    }

    public static async Task<(string Pump, OSD Data)?> ReadAsync(Stream input, CancellationToken ct)
    {
        var one = new byte[1];
        long length = 0;
        for (var digits = 0; ; digits++)
        {
            if (await input.ReadAsync(one, ct) == 0) return null;
            if (one[0] == ':' && digits > 0) break;
            if (one[0] is < (byte)'0' or > (byte)'9' || (length = length * 10 + one[0] - '0') > MaxFrame)
                throw new InvalidDataException("Firestorm sent an invalid LEAP length.");
        }
        var body = new byte[length];
        await input.ReadExactlyAsync(body, ct);
        // The viewer prefixes a "<? llsd/binary ?>\n" header.
        var start = body.AsSpan().StartsWith("<?"u8) ? Array.IndexOf(body, (byte)'\n') + 1 : 0;
        var packet = (OSDMap)OSDParser.DeserializeLLSDBinary(body[start..]);
        return (packet["pump"].AsString(), packet["data"]);
    }

    private static void Write(Stream to, OSD value)
    {
        switch (value.Type)
        {
            case OSDType.Boolean: Ascii(to, value.AsBoolean() ? "true" : "false"); break;
            case OSDType.Integer: Ascii(to, "i" + value.AsInteger().ToString(CultureInfo.InvariantCulture)); break;
            case OSDType.Real: Ascii(to, "r" + value.AsReal().ToString("R", CultureInfo.InvariantCulture)); break;
            case OSDType.UUID: Ascii(to, "u" + value.AsUUID()); break;
            case OSDType.Binary: Ascii(to, "b64\"" + Convert.ToBase64String(value.AsBinary()) + "\""); break;
            case OSDType.String or OSDType.URI or OSDType.Date: Sized(to, value.AsString()); break;
            case OSDType.Array:
                Ascii(to, "[");
                var first = true;
                foreach (var item in (OSDArray)value)
                {
                    if (!first) Ascii(to, ",");
                    first = false;
                    Write(to, item);
                }
                Ascii(to, "]");
                break;
            case OSDType.Map:
                Ascii(to, "{");
                var firstKey = true;
                foreach (KeyValuePair<string, OSD> entry in (OSDMap)value)
                {
                    if (!firstKey) Ascii(to, ",");
                    firstKey = false;
                    Sized(to, entry.Key);
                    Ascii(to, ":");
                    Write(to, entry.Value);
                }
                Ascii(to, "}");
                break;
            default: Ascii(to, "!"); break;
        }
    }

    // Length-prefixed, so no text can break out of its string.
    private static void Sized(Stream to, string text)
    {
        var bytes = Encoding.UTF8.GetBytes(text);
        Ascii(to, $"s({bytes.Length})\"");
        to.Write(bytes);
        Ascii(to, "\"");
    }

    private static void Ascii(Stream to, string text) => to.Write(Encoding.ASCII.GetBytes(text));
}
