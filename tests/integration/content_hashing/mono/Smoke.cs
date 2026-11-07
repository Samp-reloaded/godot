using System;
using System.Text;
using Godot;

public partial class Smoke : Node
{
	private static void Check(bool condition, string message)
	{
		if (!condition)
			throw new InvalidOperationException(message);
	}

	public override void _Ready()
	{
		try
		{
			const string abc = "06b05ab6733a618578af5f94892f3950";
			Check((int)HashingContext.HashType.Xxh128 == 3, "Hash enum is incompatible.");
			Check("".Xxh128Text() == "99aa06d3014798d86001c324468d497f", "Empty vector differs.");
			Check("abc".Xxh128Text() == abc, "String hash differs.");
			Check(HashingContext.HashBuffer(Encoding.UTF8.GetBytes("abc"), HashingContext.HashType.Xxh128).HexEncode() == abc,
				"Generated static buffer API differs.");
			using var context = new HashingContext();
			Check(context.Start(HashingContext.HashType.Xxh128) == Error.Ok, "Cannot start streaming context.");
			Check(context.Update(Encoding.UTF8.GetBytes("a")) == Error.Ok, "First update failed.");
			Check(context.Update(Encoding.UTF8.GetBytes("bc")) == Error.Ok, "Second update failed.");
			Check(context.Finish().HexEncode() == abc, "Streaming hash differs.");
			var directory = "user://content-hash-smoke/" + Guid.NewGuid().ToString("N");
			Check(DirAccess.MakeDirRecursiveAbsolute(directory) == Error.Ok, "Cannot create unique fixture root.");
			foreach (var text in new[] { "", "abc", "Привет, 世界 🌍", "a\0b", "e\u0301", "é" })
			{
				var bytes = Encoding.UTF8.GetBytes(text);
				var expected = text.Xxh128Text();
				Check(text.Xxh128Buffer().HexEncode() == expected, "UTF-8 string/buffer parity failed.");
				var path = directory + "/payload.bin";
				using (var file = Godot.FileAccess.Open(path, Godot.FileAccess.ModeFlags.Write))
				{
					Check(file != null, "Cannot open fixture payload.");
					file!.StoreBuffer(bytes);
				}
				Check(Godot.FileAccess.GetXxh128(path) == expected, "Generated convenience file API differs.");
				Check(Godot.FileAccess.GetHash(path, HashingContext.HashType.Xxh128) == expected, "Generated generic file API differs.");
			}
			using var packer = new PckPacker();
			Check(packer.HashAlgorithm == HashingContext.HashType.Md5, "Default PCK hashing changed.");
			packer.HashAlgorithm = HashingContext.HashType.Xxh128;
			var pack = directory + "/runtime.pck";
			Check(packer.PckStart(pack) == Error.Ok, "Cannot begin managed XXH128 PCK.");
			Check(packer.AddFileFromBuffer("res://managed-content-hash-smoke.bin", Encoding.UTF8.GetBytes("abc")) == Error.Ok,
				"Cannot append managed PCK member.");
			Check(packer.Flush() == Error.Ok, "Cannot finish managed PCK.");
			Check(ProjectSettings.LoadResourcePack(pack, false), "Cannot mount managed PCK.");
			Check(Godot.FileAccess.GetXxh128("res://managed-content-hash-smoke.bin") == abc, "Managed PCK payload differs.");
			GD.Print("CONTENT_HASH_CSHARP_OK");
			GetTree().Quit();
		}
		catch (Exception error)
		{
			GD.PushError(error.ToString());
			GetTree().Quit(1);
		}
	}
}
