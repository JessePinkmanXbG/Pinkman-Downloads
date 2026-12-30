# Pinkman Downloads

The files behind the Downloader blade in PinkmanLauncher. Only free releases that may be shared.

## Add something
Put a zip in the right folder under `files` (Apps, Plugins, Tools, Homebrew, Emulators). That is all: a minute or two later it is on the blade.

- Name it `Name 1.2.zip`. The name and version in the list come from it.
- It installs to `Hdd1:\<folder>\<Name>`, so `files/Apps/Cool App 1.0.zip` goes to `Hdd1:\Apps\Cool App`.
- **Over 25 MB:** the website does not take it in a folder. Click Releases, make one with the tag `apps` (or `plugins`, `tools`, `homebrew`, `emulators`) and attach the zip there. Up to 2 GB each.

## Update or remove something
Delete the old zip and add the new one with a higher number: the blade shows Update. Delete it to take it off the list.

## Descriptions, authors, another install folder
Write them in `items.txt`; the examples are in the file.

## If something is missing
Open the Actions tab and click the newest run. It lists every item and says what is wrong with any that were left out. GitHub also emails you. The rest stays online.

Files that look like keyvaults, CPU keys, NAND dumps or disc images are refused.

That check keeps them off the blade, but anything you upload here is still public on GitHub. If one is refused, delete it from the repo too, and treat any key in it as leaked.

## Credits
Everything belongs to its author; the names are in `items.txt`. Made one of these and want it changed or removed? Open an issue.
Source code: [hiddriver360](https://github.com/EinTim23/hiddriver360) (GPL v3), [SonusGUI](https://github.com/Byrom90/SonusGUI), [OpenXBDM](https://github.com/rovyn-win/XBDM) (MIT).

Files over 100 MB are split into `.zip.001`, `.zip.002` and so on (60 MB each). They are joined again when published.
