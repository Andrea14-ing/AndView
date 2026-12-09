# AndView manual

The details behind the [README](../README.md): every function, how it works and its limits.

- [Single instance](#single-instance)
- [Features](#features)
- [Image processing](#image-processing)
- [Known limits](#known-limits)
- [Tests](#tests)
- [AppImage build](#appimage-build)

## Single instance

AndView runs as a single instance. When it is already open, launching it again (from the file
manager, the menu or the command line) opens the image or folder in the window already running,
brings it to the front and quits. If a board or dialog is open there, the image waits until it
closes. Without a D-Bus session bus every launch runs on its own.

## Features

- The window opens maximized (F or F11 in the viewer for true full screen).
- **One window, two modes.** Opening a photo switches the window to viewer mode; Esc, Ctrl+W
  or the grid button in the status bar goes back to the browser, with the photo selected.
  Esc or the camera button in the browser's toolbar returns to the viewer as you left it,
  edits included. Opening another image, or quitting, asks first if the current one has
  unsaved edits.
- **Menus**: File, Edit, Adjust, View, **Tools**, Help. Every board (a window of its own) is in
  **Tools**, once, in both modes: Crop, Rotate / Straighten, Retouch, Edit Lab, Color Analysis
  and Measure, followed by the batch tools. From the browser, a board opens the selected image
  in the viewer first (Color Analysis reads the file directly).
- **Icon**: the icon is compiled into the program in 8 sizes (16–512 px) and given to every
  window. Docks and launchers look icons up by name, so when AndView is not installed the
  program copies them once into `~/.local/share/icons/hicolor`, and `Icon=andview` works for a
  program run from any folder.
- **Browser**: folder tree, multi-threaded thumbnails, preview with file and camera data,
  sort by name/date/size/type, rename, trash, copy/move, rotate files (EXIF kept).
- **Videos** (MP4, MOV, MKV, AVI, WebM, MTS and more) are listed with the photos, with a
  still taken from the shared thumbnail cache or made with `ffmpegthumbnailer`, and a play
  sign. Opening one shows its still with a **Play video** button (or press P) that starts the
  system's video player; the preview pane has the same button. They can be renamed, copied,
  moved and deleted with the photos; slideshow, batch convert and the image tools skip them.
- **Color management**:
  - **Opening**: an image with an embedded ICC profile (JPEG, PNG, TIFF, WebP) is converted
    into the working space, so a ProPhoto, Adobe RGB, Display P3 or linear file looks as its
    profile says, in the viewer, the browser thumbnails and preview, Compare and the batch tools.
    16-bit and float TIFF/PNG files are converted from their full-precision values (linear data
    in 8 bits would band in the shadows). The info overlay (I) names the profile.
  - **Working space**: every edit works on the same neutral space, sRGB, whatever profile the
    file came with, so a tool behaves the same on every photo. The conversions between profiles
    go through LittleCMS and the ICC connection space (CIE XYZ / Lab).
  - **Saving**: every saved file carries a profile: the one of its source file when that is an
    RGB profile (the pixels are converted to it), otherwise sRGB. This holds for Save, Save As,
    Batch Convert, the browser's rotate and the crop board, in JPEG, PNG, TIFF and WebP (BMP
    and ICO cannot hold a profile and are written in sRGB). Lossless JPEG crops and EXIF edits
    keep the file's data, profile included.
  - **Choosing the color space**: Save As and Batch Convert have a **Color profile** list:
    Original (the default, as above), sRGB, Display P3, Adobe RGB (1998), ProPhoto RGB or
    Rec. 2020. The profiles are built by LittleCMS from the standard primaries, white point and
    tone curve of each space. The choice is not remembered: every save starts at Original, and
    Ctrl+S always keeps the original profile.
  - **Limits**: the working space is 8-bit sRGB, so colors of a wide-gamut file outside sRGB
    are lost once it goes through AndView, even when it is saved back with its own profile; and
    saving 8 bits in a very wide space such as ProPhoto is coarser than in sRGB (on the test
    image, a mean difference of 0.8 levels after a round trip, against 0 in sRGB).
  - Needs LittleCMS (liblcms2-2, included in the AppImage); without it images are shown and
    saved as before, without conversion or profiles.
- **Viewer**: hold the left button to see the image at 100% and drag to look around (an image
  smaller than the window is enlarged to fill it instead; release returns to the previous view;
  Shift+drag selects an area), background preloading of the next images in the folder (switching between
  24 MP photos takes ~4 ms instead of ~170 ms), zoom (Ctrl+wheel, + / -, 0, 1), pan,
  full screen (F / Enter / double-click), slideshow (S), info overlay (I) with EXIF, histogram and the color profile.
- **Adjust** (live preview, 20 undo levels): Auto Enhance, Auto Levels, Lighting,
  **Shadows / Highlights / Tone** (see below), **Curves** (per channel, monotone spline), **Levels** (per channel,
  with Auto), Colors, Sharpen, Clarity, Blur, **Noise Reduction** (non-local means: Strength, default 30%,
  Detail and Radius; see below), Vignette, Grayscale, Sepia, Negative.
- **Crop Board** (X): crop rectangle with 8 handles, aspect ratios (free, original, 1:1, 4:3, 3:2,
  16:9, 5:4, 7:5, 2:1, portrait toggle), rule-of-thirds guides, exact X/Y/W/H fields, arrow keys to
  nudge. **Crop** applies it in the viewer (undoable); **Save Cropped As…** writes a new file.
  For an unmodified JPEG the save is **lossless**: DCT blocks are copied without recompression
  (pixel-identical to the original), the corner snaps to the 8/16 px JPEG block grid, and EXIF,
  orientation and ICC data are kept.
- **Edit**: crop to a Shift+drag selection (Ctrl+Shift+X), remove red eye, resize, rotate/flip,
  add text, add border.
- **Rotate / Straighten board** (Ctrl+Shift+R): live preview with an adjustable guide grid (G);
  angle by slider, spin box (0.01°) or arrow keys (±0.1°, Shift ±1°); drag a line along
  something that should be level or upright and the image turns to match (Auto, Horizontal or
  Vertical). The result can be auto-cropped with no empty corners, keeping the aspect ratio or
  maximizing the area, or keep its size / expand the canvas with a fill color.
- **Shadows / Highlights / Tone** (Ctrl+Shift+H): an edge-aware luminance map decides which
  regions are dark or bright, so whole areas are lifted or recovered without halos.
  - Shadows: amount and **range** (the level up to which dark areas are affected).
  - Highlights: amount and **range** (the level from which bright areas are affected).
  - Tone: radius of the luminance map, **midtone contrast** (an S curve that keeps black and
    white in place) and **saturation**.
  - A tonal strip shows the reach of each correction along the gray scale, and **Show affected
    areas** paints shadows in blue and highlights in orange on the preview (never on the result).
- **Edit Lab** (Ctrl+Shift+L): a board to try quick edits with a live preview.
  - Channels: All / R / G / B, optionally shown as gray.
  - Blur ◂ ▸ Sharpen on one bar; Brightness and Contrast.
  - Edge detection: Sobel, Prewitt, Scharr, Roberts, Laplacian, Canny and Difference of
    Gaussians, with smoothing, strength, threshold, mix with the image and invert.
  - **Keep Step** stacks the current edit so the next one works on its result (for example
    blur, then edges); **Undo Step** (Ctrl+Z) takes it back for editing; **Reset to Original**
    drops everything. Hold the left button on the image to see the original.
  - **Apply** replays every step on the full-size image (one undo level in the viewer);
    **Cancel** or Esc leaves the image as it was. Edges work on luminance.
- **Measure board** (M): distances on the image.
  - Scale from the **sensor size** (19 common formats from 1/3.2" to 54 × 40 mm medium format,
    custom sizes, or **from EXIF**: focal plane resolution, else the 35 mm equivalent focal
    length), from the **pixel pitch**, or from a **reference length** drawn along something of
    known size.
  - One scale for both axes, taken from the side that spans the whole sensor, so images from
    in-camera 16:9 / 4:3 / 1:1 modes measure correctly (a note shows the difference); the
    sensor is turned for portrait images. **Magnification** converts lengths on the sensor to
    lengths on the object.
  - Drag (or click two points) to measure, drag an end to adjust, Shift snaps to 0°/45°/90°;
    wheel zooms, right drag pans, a loupe shows the pixels while placing a point.
  - Numbered measurements in a table (length, Δx, Δy, pixels, angle) in µm, mm, cm, m or
    inches; **Copy** (tab separated) or **Save CSV**; **Draw on Image** writes them into the
    image (undoable). The scale settings are remembered.
- **QR Code board** (Q; Tools menu in the viewer and the browser): drag a rectangle around a QR
  code and it is read when the button is released (drag inside the rectangle to move it; a
  Shift+drag selection in the viewer is read as soon as the board opens). **Whole Image** looks
  everywhere; several codes are read together and outlined in green. Small, turned and
  light-on-dark codes are read too (the rectangle is also tried enlarged and inverted).
  - A **link** (http, https, ftp, or an address starting with www.) is never opened by itself: a
    question shows the web site and the whole address, with **Cancel** as the default; **Open
    Link…** asks again. Other schemes, such as `javascript:`, are shown as text.
  - Other content is shown field by field: **Wi-Fi** (network, security, password), **contacts**
    (vCard, MECARD), **e-mail** (mailto, MATMSG), **phone**, **SMS**, **place** (geo) and
    **calendar events**, always followed by the text as read; plain text is shown as it is.
    **Copy Text** copies the content of every code found.
  - The codes are read with **zbar**, loaded when the board needs it (package `libzbar0t64`, or
    `libzbar0` on older systems; it travels inside the AppImage). Without it the board says so.
- **Noise Reduction** (Ctrl+N) uses non-local means: each pixel is averaged with the pixels
  nearby whose 3×3 neighbourhood looks like its own, so noise goes while edges and textures,
  which only match themselves, stay; color noise goes too.
  - **Strength** (0–100%, default 30%): how much noise is removed (the noise level the filter
    expects, up to 30 levels at 100%). 0% changes nothing.
  - **Detail** (default 50%): how alike two areas must be to be averaged. Higher keeps more
    fine texture (and some noise); lower smooths more.
  - **Radius** (2–10 px, default 3): how far around each pixel similar areas are looked for.
    Larger finds more matches and removes coarser, blotchy noise, but is slower.
  On a test photo with added noise it leaves a third less error than the previous filter
  (RMSE 3.7 instead of 5.5); a 24 MP photo takes about 4 s on 14 cores.
- Adjustment dialogs are non-modal and open in the bottom-right corner, so the window manager
  does not dim the image; the image stays where it is while a dialog is open.
- **Retouch board** (D; C opens it on the clone stamp, Ctrl+H on the healing brush):
  - Drawing: Pen, Highlighter, Line, Arrow (Shift snaps to 45°), Rectangle, Ellipse, Text.
  - Retouching: Clone Stamp (Ctrl+click sets the source), Healing Brush / spot removal
    (automatic source search or Ctrl+click), Blur, Sharpen, **Film Grain**, Lighten (dodge),
    Darken (burn), Saturate, Desaturate.
  - **Restore Original** is a button, not a brush: one click brings the whole image back to how it
    was when the board opened (Ctrl+Z undoes it).
  - Sharpen and Film Grain compute their effect once per stroke, from the image
    as it was when the stroke began; the brush only sets how much of it shows, so going over
    the same spot within a stroke does not pile up. Each has **Apply to Whole Image**.
    - Sharpen works on luminance only and never beyond the darkest and brightest neighbours
      (plus 20%): no halos, and no channel ever clips, so colors are not washed out towards
      gray even after many strokes. Strength up to 300%, radius 0.3–8 px.
    - Film Grain: strength, grain size (0.5–8 px), roughness (a finer second layer) and
      monochrome or color grain; strongest in the midtones, like film, and the same grain at a
      given spot every time.
  - Size, hardness, strength and the options each tool uses (color, font, fill, radius,
    grain); `[` `]` change the brush size; its own undo/redo. The tool panel keeps its width
    when the window is enlarged.
- **Metadata** (E in the viewer, Ctrl+I in the browser): file details, full EXIF table with
  filter, GPS position with altitude and an OpenStreetMap link, XMP packet, ICC/IPTC presence,
  JPEG encoding details. Edit title, artist, copyright, date taken, camera, comment without
  recompressing. Lossless removal of EXIF/GPS/XMP/IPTC from JPEGs (single or batch).
  EXIF is preserved when saving edited JPEGs and in batch conversion.
  Every saved or converted file records **AndView 1.6** as the processing software (EXIF
  `Software` tag for JPEG, also on lossless crops; `Software` text chunk for PNG).
- **Color Analysis board** (A), the integrated
  Color Inspector AA: hover to read the color under a circular sampling area (radius 0–50 px,
  default 10; RGB and CIELAB are averaged over the circle) as RGB (8 or 16 bit), RGB 0–1, hex,
  HSV, CIELAB, CIELCH and XYZ (D65), with a swatch, the CIE 1931 xy diagram and an L* bar.
  Click to record numbered measurements and export them to a text report
  (`<image>_<YYYYMMDD>_PixelData.txt`). Values come from the file's own data: 16 bit for 16-bit
  TIFF (also float) and PNG; the embedded ICC profile is named and the image is shown
  converted to sRGB through it (LittleCMS, loaded at run time). RGB, hex and HSV are the
  file's own values; **XYZ, CIELAB, CIELCH and xy are colorimetric**: with a profile other than
  sRGB they go through it (adapted from the ICC D50 to D65 with Bradford), so the same color
  reads the same in any color space (the original program assumed sRGB for every file). The
  xy diagram draws the **gamut of the profile in use** as a triangle (its primaries, through
  the same conversion as the measurements, so in D65 like the rest of the diagram) and, for a
  profile other than sRGB, the sRGB triangle dashed for comparison; the report lists the
  triangle's corners. The board analyzes the image it was opened on; with unsaved edits it
  measures the edited image.
- **Compare** 2–4 images with synchronized zoom and pan (select and press P).
- **Save As** (Ctrl+Shift+S) picks the file type (JPEG, PNG, TIFF, WebP, BMP, ICO); the file name
  extension follows it. Options per format: JPEG quality, chroma subsampling (4:4:4, 4:2:2,
  4:2:0), progressive (JPEGs are always written with optimized Huffman coding: smaller files,
  identical pixels); PNG compression level 0–9; TIFF compression (none,
  LZW, Deflate, PackBits, JPEG); WebP quality and content preset. The choices are remembered
  and also used by Ctrl+S.
- **JPEG quality of the original**: a JPEG is saved by default at the quality it already has,
  estimated from its quantization tables (the IJG quality whose standard tables are closest; for
  cameras and programs with their own tables, the nearest equivalent). Ctrl+S uses it; Save As
  starts its Quality slider from it (the tooltip tells the value), and that value is not stored as
  the preference. The crop board and the browser's Rotate and save do the same. Images that are
  not JPEG use the quality preference.
- **Batch convert / resize** (Ctrl+B) and **batch rename** (Ctrl+M) work on the **selected**
  images only (Tools menu, browser toolbar and right-click menu; in the viewer they
  take the browser selection, or the image shown). Batch convert has the same format options as
  Save As, and:
  - **Destination**: the images' own folder, a **subfolder** of it (pick an existing one from
    the list, two levels deep, or type a new name such as `web` or `export/small`: it is created
    at start), or any other folder. The full path is shown under the choices.
  - **Resize** to a common size picked by its long side (640 VGA … 1920 Full HD … 3840 4K UHD …
    7680 8K) or typed. With **Keep aspect ratio** only the long side counts; without it every
    image becomes exactly long × short side, portrait images staying portrait. Smaller images
    are not enlarged unless asked.
  - **JPEG images keep their own quality** (on by default, remembered): each JPEG is converted at
    its own quality, the Quality slider is used for the other images.

  Name patterns:

  | Token | Meaning |
  |---|---|
  | `YYYY MM DD hh mm ss` | date and time taken (EXIF DateTimeOriginal; for MP4/MOV videos their creation time; else the file date) |
  | `@` | your text, e.g. the place; when empty it disappears with one separator |
  | `*` | original name without extension |
  | `###` | counter, zero-padded to the number of `#` |

  The default `YYYY-MM-DD_hhmmss_@_*` gives `2024-05-01_123456_Rome_IMG_0001.jpg`. The rename
  window previews every new name and where its date came from; names already taken get `-2`,
  `-3`… so nothing is overwritten.

F1 lists the shortcuts in the browser and in the viewer. Settings, including the preload count
and cache memory limit, are stored in `~/.config/andview/settings.ini`.

## Image processing

All filters run on every CPU core. Measured with `make bench` (tests/bench.c) on a 24 MP photo:

| Operation | Method | Time |
|---|---|---|
| Blur | exact gaussian kernel (sigma < 4), else three box passes sized to match sigma | ~0.15 s |
| Sharpen | unsharp mask on luminance only (no colour fringes), soft threshold | ~0.12 s |
| Clarity | luminance minus an edge-aware (guided filter) base: textures gain punch, no halos | ~0.11 s |
| Noise reduction | non-local means, 3×3 patches | ~4 s |
| Shadows / Highlights / Tone | edge-aware luminance mask (fast guided filter), tonal ranges; halo 14 levels instead of 47 | ~0.3 s |
| Brightness | lift towards white / scale towards black: no highlight clipping | LUT |
| Resize, batch resize | area-integrating filter, alias-free | ~0.1 s |

Deleting on a location without a trash (USB sticks, network shares, /tmp) asks before
deleting permanently.

## Known limits

- Saving an edited JPEG recompresses it; the embedded EXIF thumbnail is dropped.
- Readable formats depend on the installed gdk-pixbuf loaders (RAW, HEIF and AVIF need
  their own packages).
- Editing and stripping metadata in place is supported for JPEG files only.

## Tests

`make bench` measures the image algorithms. `tests/gui/` holds the GUI suites:
they drive the program through XTest inside an isolated Xephyr display (`:7`), never on the
desktop itself, on test images and videos that `fixtures.py` generates.

```bash
tests/gui/run_all.sh                 # all suites, in a temporary folder
tests/gui/run_all.sh /tmp/t color    # one suite, keeping results and screenshots in /tmp/t
```

Suites: `viewer` (navigation, editing, dialogs, save, delete, slideshow), `tools` (retouch,
browser, compare, batch), `rotate`, `save` (selection-only batch, date names, Save As
options), `modes` (one window), `color` (Color Analysis against a reference of
ColorAnalysis.py), `video`, `shadows` (tonal ranges, contrast, saturation, mask, image not
shifted), `lab` (Edit Lab: channels, all edge algorithms, steps, apply / cancel), `measure` (scale
from sensor, EXIF and reference length, crop and portrait images, editing, CSV, draw on image),
`batch` (Batch Convert: subfolder destination, size presets, aspect ratio on and off, optimized JPEG),
`profiles` (the source profile, or sRGB, or a chosen color space embedded on Save, Save As and Batch
Convert, with the right colors), `colorspaces` (the same nine colors in seven color spaces, linear ProPhoto
included, read by the Color Analysis board against values computed from each profile without LittleCMS, and its
gamut triangle at each profile's primaries),
`retouch` (panel width, sharpen strength and colors, no pile-up within a stroke, noise reduction, film
grain: amount, monochrome and color, size; undo), `single` (a second launch hands its image, folder or relative
path over to the running window and quits; over an open board the image waits for it to close),
`quality` (a JPEG keeps its own quality on Save, Save As and Batch Convert; other images use the preference),
`qr` (QR Code board: only the codes in the rectangle, a link asks first and opens only when confirmed, through a
test browser that writes the address to a file; Copy Text, Whole Image).
The suites stop only the AndView copies they started on the test display, never your own, and run
on a private D-Bus session bus (`testbus.py`), so a test launch never hands its file to your AndView. They need Xephyr, python3-xlib, Pillow, ImageMagick and GStreamer.

## AppImage build

It is compiled in its own folder (`./andview`, `build/` and the .deb are not touched) and
carries libexif, libtiff with its codecs, libjpeg, LittleCMS and zbar; GTK 3 and the rest of the
desktop stack come from the system. It needs glibc 2.38 or newer (Debian 13, Ubuntu 24.04,
Fedora 39 and later) and FUSE (or run it with `--appimage-extract-and-run`). Settings are
shared with the installed program (`~/.config/andview`). appimagetool is kept in
`packaging/cache`.
