# Source this to build with the right macOS SDK.
#
# SwiftUI in the macOS 27 SDK needs compiler plugins that ship only with Xcode.
# Without Xcode selected, use the newest macOS 26 SDK from the Command Line Tools.
if [[ -z "${SDKROOT:-}" && "$(xcode-select -p)" == */CommandLineTools ]]; then
  for sdk in /Library/Developer/CommandLineTools/SDKs/MacOSX26*.sdk; do
    [[ -d "$sdk" ]] && export SDKROOT="$sdk"
  done
fi
