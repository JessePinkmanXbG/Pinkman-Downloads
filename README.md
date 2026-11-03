# LoungeDeluxe XeLL

Custom XeLL Reloaded build: hand-drawn demon and snake logo plus a "LoungeDeluxe" title,
pinned to the top right of the screen, orange text on black.

`overlay/source/lv2/` holds the two changed files. The GitHub Actions workflow applies them
on top of https://github.com/barrenechea/xell-reloaded and builds with its libxenon toolchain.
Download the result from the workflow run's `loungedeluxe-xell` artifact.

For J-Runner, replace `xeBuild\data\xell-gggggg.bin` with the built `xell-gggggg.bin`.
