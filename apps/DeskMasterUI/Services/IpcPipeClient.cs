using System;
using System.Buffers.Binary;
using System.IO;
using System.IO.Pipes;
using System.Text;
using System.Threading;
using System.Threading.Tasks;

namespace DeskMasterUI.Services;

internal sealed class IpcPipeClient
{
    private const ushort FrameMagic = 0x444D;  // "DM"
    private const byte ProtocolVersion = 1;
    private const byte MsgTypeRequest = 1;
    private const byte MsgTypeResponse = 2;
    private const uint MaxPayloadBytes = 4 * 1024 * 1024;
    private const int HeaderSize = 12;

    private readonly string _shortPipeName;

    public IpcPipeClient(string pipeName)
    {
        const string prefix = @"\\.\pipe\";
        _shortPipeName = pipeName.StartsWith(prefix, StringComparison.OrdinalIgnoreCase)
            ? pipeName[prefix.Length..]
            : pipeName;
    }

    public async Task<string> SendRequestAsync(
        string requestJson,
        uint requestId = 1,
        int timeoutMs = 2500,
        CancellationToken cancellationToken = default)
    {
        await using var pipe = new NamedPipeClientStream(
            ".",
            _shortPipeName,
            PipeDirection.InOut,
            PipeOptions.Asynchronous);

        await pipe.ConnectAsync(timeoutMs, cancellationToken);

        byte[] payload = Encoding.UTF8.GetBytes(requestJson);
        if (payload.Length > MaxPayloadBytes)
        {
            throw new InvalidOperationException("IPC payload exceeds 4 MB limit.");
        }

        byte[] header = new byte[HeaderSize];
        BinaryPrimitives.WriteUInt16LittleEndian(header.AsSpan(0, 2), FrameMagic);
        header[2] = ProtocolVersion;
        header[3] = MsgTypeRequest;
        BinaryPrimitives.WriteUInt32LittleEndian(header.AsSpan(4, 4), requestId);
        BinaryPrimitives.WriteUInt32LittleEndian(header.AsSpan(8, 4), (uint)payload.Length);

        await pipe.WriteAsync(header, cancellationToken);
        if (payload.Length > 0)
        {
            await pipe.WriteAsync(payload, cancellationToken);
        }
        await pipe.FlushAsync(cancellationToken);

        byte[] respHeader = new byte[HeaderSize];
        await ReadExactAsync(pipe, respHeader, cancellationToken);

        ushort magic = BinaryPrimitives.ReadUInt16LittleEndian(respHeader.AsSpan(0, 2));
        byte version = respHeader[2];
        uint respLen = BinaryPrimitives.ReadUInt32LittleEndian(respHeader.AsSpan(8, 4));
        uint responseId = BinaryPrimitives.ReadUInt32LittleEndian(respHeader.AsSpan(4, 4));
        if (magic != FrameMagic || version != ProtocolVersion || respLen > MaxPayloadBytes ||
            respHeader[3] != MsgTypeResponse || responseId != requestId)
        {
            throw new InvalidDataException($"Invalid IPC response frame header (magic=0x{magic:X}, ver={version}, len={respLen}).");
        }

        byte[] respBody = new byte[respLen];
        if (respLen > 0)
        {
            await ReadExactAsync(pipe, respBody, cancellationToken);
        }
        return Encoding.UTF8.GetString(respBody);
    }

    private static async Task ReadExactAsync(Stream stream, byte[] buffer, CancellationToken ct)
    {
        int offset = 0;
        while (offset < buffer.Length)
        {
            int read = await stream.ReadAsync(buffer.AsMemory(offset, buffer.Length - offset), ct);
            if (read == 0)
            {
                throw new EndOfStreamException("IPC pipe closed prematurely.");
            }
            offset += read;
        }
    }
}
