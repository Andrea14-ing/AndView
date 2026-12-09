<p align="center"><img src="data/andview.png" width="128" alt="AndView icon"></p>

# AndView

A fast image browser, viewer and editor for Windows, written in C with GTK 3.

AndView opens a folder of photos, moves through them without waiting simply by scrolling the mouse, and has the tools to
adjust, retouch, measure and convert them in the same window. Embedded color profiles are
respected when an image is shown and when it is saved.

![The browser: folders, thumbnails and a preview](docs/screenshots/browser.jpg)

## Download

Version 1.6, for 64-bit Windows 10 and 11:

| File | For |
|---|---|
| [**Installer**](https://github.com/Andrea14-ing/AndView/releases/download/v1.6/AndView-1.6-windows-x64-setup.exe) | Installs for the current user, without administrator rights, with a Start menu entry and an uninstaller. AndView appears under **Open with** for images, and does not change your default programs |

The installer is not digitally signed, so Windows SmartScreen may warn the first time: choose
**More info**, then **Run anyway**.

All versions are on the [Releases page](https://github.com/Andrea14-ing/AndView/releases).

## Main functions

- **Browse**: thumbnails, folder tree, preview, sorting, renaming, moving and Recycle Bin. Videos are listed too, and open in the system player.
- **View**: instant switching between photos, zoom, full screen, slideshow, histogram and EXIF overlay, side-by-side comparison of up to 4 images.
- **Adjust**: shadows and highlights, curves, levels, colors, sharpening, clarity and noise reduction, with live preview and undo.
- **Crop and straighten**: lossless crop for unedited JPEGs, straightening by drawing a line along the horizon.
- **Retouch**: clone stamp, healing brush, dodge and burn, film grain, shapes, arrows and text.
- **Edit Lab**: channels, blur, sharpening and seven edge detection algorithms to try out and stack.
- **Color Analysis**: RGB, HSV, CIELAB, CIELCH and XYZ of any point, with the profile's gamut on the CIE diagram.
- **Measure**: real distances on the image, from the sensor size or a known length, with CSV export.
- **QR codes**: draw a rectangle around a QR code to read it, or look in the whole image. A link shows its web site and opens only after you confirm; Wi-Fi networks, contacts, e-mail, phone numbers, places and events are shown field by field, and the text can be copied.
- **Batch**: convert, resize and rename the selected images, using the date taken if you like.
- **Metadata**: view and edit EXIF, see GPS and XMP data, remove metadata from JPEGs without recompressing.
- **Formats**: saves JPEG, PNG, TIFF, WebP, BMP and ICO. Opens these and GIF, SVG, AVIF and more: everything needed is included. HEIC (HEIF) photos are not supported.

The [manual](docs/MANUAL.md) describes each function in detail.

## Screenshots

| | |
|:---:|:---:|
| ![Viewer with the information overlay and histogram](docs/screenshots/viewer.jpg) | ![Shadows / Highlights dialog over the photo](docs/screenshots/adjust.jpg) |
| **Viewer** with information and histogram | **Shadows / Highlights / Tone** with live preview |
| ![Retouch board with an ellipse and an arrow](docs/screenshots/retouch.jpg) | ![Edit Lab showing Sobel edges](docs/screenshots/lab.jpg) |
| **Retouch** board | **Edit Lab**: edge detection |
| ![Color Analysis board with CIE diagram](docs/screenshots/color.jpg) | ![Measure board with two measurements](docs/screenshots/measure.jpg) |
| **Color Analysis** with the CIE 1931 diagram | **Measure**: distances from the sensor size |
| ![QR Code board with a link and a Wi-Fi network read](docs/screenshots/qr.jpg) | ![Batch Convert window](docs/screenshots/batch.jpg) |
| **QR codes**: a link and a Wi-Fi network read | **Batch Convert / Resize** |

## Build from source

The Windows version is in the `windows` branch of the repository; `main` is the Linux version.

Install [MSYS2](https://www.msys2.org), open its **MSYS2 UCRT64** shell, then install the
dependencies and compile:

```bash
pacman -S --needed git make mingw-w64-ucrt-x86_64-{gcc,pkgconf,gtk3,libexif,libtiff,libpng,libjpeg-turbo,lcms2,zbar,webp-pixbuf-loader,libavif,adwaita-icon-theme,nsis}
git clone -b windows https://github.com/Andrea14-ing/AndView.git
cd AndView
make
./andview.exe [folder | image]
```

The program built this way needs the MSYS2 libraries, so it runs from that shell. To get one
that runs on any PC:

| Command | Result |
|---|---|
| `make dist` | builds the installer in `dist/`, with every library inside |
| `make check` | tests what is specific to Windows: file names, formats, color profiles, Recycle Bin |
| `make bench` | measures the image algorithms |

## Main shortcuts

| Key | Action | Key | Action |
|---|---|---|---|
| F | Full screen | Ctrl+Shift+H | Shadows / Highlights |
| S | Slideshow | Ctrl+N | Noise reduction |
| I | Information and histogram | X | Crop |
| Esc | Back to the browser | Ctrl+Shift+R | Rotate / straighten |
| P | Compare (in the browser) | D | Retouch |
| Ctrl+B | Batch convert (in the browser) | Ctrl+Shift+L | Edit Lab |
| Ctrl+M | Batch rename (in the browser) | A | Color Analysis |
| Ctrl+Shift+S | Save As | M | Measure |
| Ctrl+C | Copy the image (in the viewer) | Q | QR codes |

F1 shows the full list.

## Feedback

Found a problem or have a suggestion? [Open an issue](https://github.com/Andrea14-ing/AndView/issues).

## License

Copyright © 2026 Andrea Ancillao.

AndView is free software: you can redistribute it and/or modify it under the terms of the GNU
General Public License as published by the Free Software Foundation, either version 3 of the
License, or (at your option) any later version. It is distributed in the hope that it will be
useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
FITNESS FOR A PARTICULAR PURPOSE. See [LICENSE](LICENSE) for the full text.

The installer carries other free libraries, with their licenses and the links to their source code
in the `licenses` folder, next to `andview.exe`.

The photos in the screenshots are by other authors and have their own licenses: see the
[credits](docs/screenshots/CREDITS.md).
