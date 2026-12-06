$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing
Add-Type -ReferencedAssemblies System.Drawing -TypeDefinition @'
using System;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.Drawing.Imaging;
using System.IO;

public static class SoundDeskIconAssets
{
    static Color ColorFrom(int rgb) { return Color.FromArgb(unchecked((int)0xff000000) | rgb); }

    static void DrawPulse(Graphics graphics, float width, params PointF[] points)
    {
        using (var pen = new Pen(ColorFrom(0x71ebdd), width))
        {
            pen.StartCap = LineCap.Round;
            pen.EndCap = LineCap.Round;
            pen.LineJoin = LineJoin.Round;
            graphics.DrawLines(pen, points);
        }
    }

    static Bitmap DrawAppIcon(int size, float inset, bool rim)
    {
        var bitmap = new Bitmap(size, size, PixelFormat.Format32bppArgb);
        using (var graphics = Graphics.FromImage(bitmap))
        {
            graphics.SmoothingMode = SmoothingMode.AntiAlias;
            graphics.ScaleTransform(size / 48f, size / 48f);
            var circle = new RectangleF(inset, inset, 48 - 2 * inset, 48 - 2 * inset);
            using (var fill = new LinearGradientBrush(circle, ColorFrom(0x274852), ColorFrom(0x14252e), 120f))
                graphics.FillEllipse(fill, circle);
            if (rim)
            {
                using (var edge = new Pen(ColorFrom(0x527681), 1.15f))
                    graphics.DrawEllipse(edge, circle);
            }
            DrawPulse(graphics, size <= 24 ? 3.8f : 2.8f,
                new PointF(10, 25), new PointF(16.5f, 25), new PointF(20, 18),
                new PointF(24, 31.5f), new PointF(29, 15), new PointF(33, 25), new PointF(38, 25));
        }
        return bitmap;
    }

    static Bitmap DrawFileIcon(int size)
    {
        var bitmap = new Bitmap(size, size, PixelFormat.Format32bppArgb);
        using (var graphics = Graphics.FromImage(bitmap))
        using (var paper = new GraphicsPath())
        {
            graphics.SmoothingMode = SmoothingMode.AntiAlias;
            graphics.ScaleTransform(size / 48f, size / 48f);
            paper.StartFigure();
            paper.AddLine(8, 3.5f, 29, 3.5f);
            paper.AddLine(29, 3.5f, 42, 16.5f);
            paper.AddLine(42, 16.5f, 42, 41);
            paper.AddArc(35, 37.5f, 7, 7, 0, 90);
            paper.AddArc(4.5f, 37.5f, 7, 7, 90, 90);
            paper.AddArc(4.5f, 3.5f, 7, 7, 180, 90);
            paper.CloseFigure();

            using (var fill = new LinearGradientBrush(new RectangleF(0, 3, 48, 42), ColorFrom(0xffffff), ColorFrom(0xd7e9ef), 90f))
                graphics.FillPath(fill, paper);
            using (var fold = new SolidBrush(ColorFrom(0xabc4ce)))
                graphics.FillPolygon(fold, new[] { new PointF(29, 3.5f), new PointF(42, 16.5f), new PointF(29, 16.5f) });
            using (var edge = new Pen(ColorFrom(0x587681), size <= 24 ? 2f : 1f))
            {
                edge.LineJoin = LineJoin.Round;
                graphics.DrawPath(edge, paper);
            }

            var label = new RectangleF(8, 20, 31, 19.5f);
            using (var strip = new LinearGradientBrush(label, ColorFrom(0x264c57), ColorFrom(0x162f3a), 90f))
            using (var rounded = new GraphicsPath())
            {
                const float diameter = 6;
                rounded.AddArc(label.Left, label.Top, diameter, diameter, 180, 90);
                rounded.AddArc(label.Right - diameter, label.Top, diameter, diameter, 270, 90);
                rounded.AddArc(label.Right - diameter, label.Bottom - diameter, diameter, diameter, 0, 90);
                rounded.AddArc(label.Left, label.Bottom - diameter, diameter, diameter, 90, 90);
                rounded.CloseFigure();
                graphics.FillPath(strip, rounded);
            }
            DrawPulse(graphics, size <= 24 ? 3.2f : 2.25f,
                new PointF(12, 30), new PointF(17.5f, 30), new PointF(20.3f, 25.5f),
                new PointF(24, 34.8f), new PointF(28, 24), new PointF(31, 30), new PointF(35, 30));
        }
        return bitmap;
    }

    static void WriteIcoFrame(BinaryWriter writer, Bitmap bitmap)
    {
        int size = bitmap.Width;
        if (size == 256)
        {
            writer.Flush();
            bitmap.Save(writer.BaseStream, ImageFormat.Png);
            return;
        }

        int maskStride = ((size + 31) / 32) * 4;
        writer.Write(40);                       // BITMAPINFOHEADER size
        writer.Write(size);
        writer.Write(2 * size);                 // XOR pixels and AND mask
        writer.Write((ushort)1);
        writer.Write((ushort)32);
        writer.Write(0);                        // BI_RGB
        writer.Write((size * 4 + maskStride) * size);
        for (int field = 0; field < 4; ++field) writer.Write(0);

        var mask = new byte[maskStride * size];
        for (int y = size - 1; y >= 0; --y)
        {
            for (int x = 0; x < size; ++x)
            {
                Color pixel = bitmap.GetPixel(x, y);
                writer.Write(pixel.ToArgb());
                if (pixel.A == 0)
                    mask[(size - 1 - y) * maskStride + x / 8] |= (byte)(0x80 >> (x % 8));
            }
        }
        writer.Write(mask);
    }

    static void WriteIco(string path, Func<int, Bitmap> draw)
    {
        int[] sizes = { 16, 20, 24, 32, 40, 48, 64, 96, 128, 256 };
        using (var writer = new BinaryWriter(File.Create(path)))
        {
            writer.Write((ushort)0);
            writer.Write((ushort)1);
            writer.Write((ushort)sizes.Length);
            int offset = 6 + 16 * sizes.Length;
            var frames = new byte[sizes.Length][];
            for (int i = 0; i < sizes.Length; ++i)
            {
                int size = sizes[i];
                using (var bitmap = draw(size))
                using (var frame = new BinaryWriter(new MemoryStream()))
                {
                    WriteIcoFrame(frame, bitmap);
                    frames[i] = ((MemoryStream)frame.BaseStream).ToArray();
                }
                byte dimension = size == 256 ? (byte)0 : (byte)size;
                writer.Write(dimension);
                writer.Write(dimension);
                writer.Write((ushort)0);
                writer.Write((ushort)1);
                writer.Write((ushort)32);
                writer.Write(frames[i].Length);
                writer.Write(offset);
                offset += frames[i].Length;
            }
            foreach (byte[] frame in frames) writer.Write(frame);
        }
    }

    static void WriteAppIcon(string path, int size, float inset, bool rim)
    {
        using (var bitmap = DrawAppIcon(size, inset, rim))
            bitmap.Save(path, ImageFormat.Png);
    }

    public static void Generate(string directory)
    {
        string appLogo = Path.Combine(directory, "Square44x44Logo");
        int[] targetSizes = { 16, 20, 24, 30, 32, 36, 40, 48, 60, 64, 72, 80, 96, 256 };
        foreach (int size in targetSizes)
        {
            string target = appLogo + ".targetsize-" + size;
            WriteAppIcon(target + ".png", size, 2, true);
            WriteAppIcon(target + "_altform-unplated.png", size, 2, true);
            WriteAppIcon(target + "_altform-lightunplated.png", size, 2, false);
        }

        int[] standardScales = { 100, 200, 400 };
        foreach (int scale in standardScales)
        {
            string suffix = scale == 100 ? ".png" : ".scale-" + scale + ".png";
            WriteAppIcon(appLogo + suffix, 44 * scale / 100, 2, true);
            WriteAppIcon(Path.Combine(directory, "Square150x150Logo" + suffix), 150 * scale / 100, 6, true);
        }

        int[] storeScales = { 100, 125, 150, 200, 400 };
        foreach (int scale in storeScales)
        {
            string suffix = scale == 100 ? ".png" : ".scale-" + scale + ".png";
            WriteAppIcon(Path.Combine(directory, "StoreLogo" + suffix), (50 * scale + 50) / 100, 4, true);
        }
        WriteIco(Path.Combine(directory, "SoundDeskAudio.ico"), DrawFileIcon);
        WriteIco(Path.Combine(directory, "SoundDesk.ico"), size => DrawAppIcon(size, 2, true));
    }
}
'@

[SoundDeskIconAssets]::Generate((Join-Path $PSScriptRoot 'Assets'))
