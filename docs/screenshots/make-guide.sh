#!/usr/bin/env bash
# Capture the handbook on a private X display using generated photos.
# Run from the checkout after a full build. Needs the README screenshot
# tools, plus Openbox, gsettings and the WebP encoder in ImageMagick.
# Video builds also use ffmpeg with libvpx for a silent camera pan.
set -euo pipefail

root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)"
readonly root
cd "${root}"
readonly output="${GGAZE_GUIDE_OUTPUT:-${root}/docs/guide/images}"
readonly build_dir="${root}/${GGAZE_BUILD:-build}"

# Keep the real desktop, D-Bus instance and preferences out of the session.
if [[ ${1:-} != --capture ]]; then
   work="$(mktemp -d "${build_dir}/guide.XXXXXXXX")"
   trap 'rm -rf -- "${work}"' EXIT
   mkdir -p "${work}"/{config,cache,runtime} "${output}"
   chmod 700 "${work}/runtime"
   python3 docs/screenshots/make-images.py "${work}/Coast"
   mkdir -p "${work}/Trip"/{Mountains,Sea,Forest} "${work}/Camera"
   cp "${work}/Coast"/0{1,2}-*.jpg "${work}/Trip/Mountains/"
   cp "${work}/Coast"/05-*.jpg "${work}/Trip/Sea/"
   cp "${work}/Coast"/07-*.jpg "${work}/Trip/Forest/"
   cp tests/fixtures/bayer.dng "${work}/Camera/frame.dng"
   cp "${work}/Coast"/01-*.jpg "${work}/Camera/frame.jpg"
   if grep -q '^#define GGAZE_HAVE_VIDEO 1' "${build_dir}/ggaze-config.h"; then
      mkdir -p "${work}/Mixed"
      cp "${work}/Coast"/0{1,2,4,5,6,7,8}-*.jpg "${work}/Mixed/"
      ffmpeg -loglevel error -loop 1 -framerate 24 -i "${work}/Coast"/03-*.jpg \
         -t 12 -vf 'crop=1024:576:48*t:(ih-oh)/2,format=yuv420p' \
         -c:v libvpx -threads 3 -deadline realtime -b:v 2M \
         "${work}/Mixed/03-pan.webm"
   fi
   env -u WAYLAND_DISPLAY GDK_BACKEND=x11 GTK_A11Y=none \
      GSETTINGS_SCHEMA_DIR="${build_dir}/data" GSETTINGS_BACKEND=keyfile \
      XDG_RUNTIME_DIR="${work}/runtime" XDG_CONFIG_HOME="${work}/config" \
      XDG_CACHE_HOME="${work}/cache" ADW_DEBUG_COLOR_SCHEME=prefer-dark \
      DBUS_SESSION_BUS_ADDRESS=unix:path=/nonexistent GIO_USE_VFS=local \
      LC_ALL=C.UTF-8 GSK_RENDERER=cairo \
      xvfb-run -a -s '-screen 0 1120x760x24' \
      bash "${root}/docs/screenshots/make-guide.sh" --capture "${work}"
   cp "${work}"/*.webp "${output}/"
   exit
fi

readonly work="${2:?missing temporary directory}"
# Refuse direct invocation of the internal stage on a desktop session.
[[ ${XDG_RUNTIME_DIR:-} == "${work}/runtime" &&
   ${XDG_CONFIG_HOME:-} == "${work}/config" &&
   ${GSETTINGS_BACKEND:-} == keyfile && ${work} == "${build_dir}"/guide.* ]]
readonly photos="${work}/Coast"
readonly schema=org.buetow.ggaze
gsettings set "${schema}" window-geometry '(1120, 760, 0, true)'
gsettings set "${schema}" thumbnail-size 192
gsettings set "${schema}" destinations \
   "[('Keep', './Keep'), ('Print', './Keep/Print'), ('Review', './Review')]"
gsettings set "${schema}" editors "[('GIMP', 'gimp %f'), ('Krita', 'krita %f')]"
gsettings set "${schema}" scripts "[('Show filename', 'notify-send Photo %f')]"

openbox --config-file /etc/xdg/openbox/rc.xml >/dev/null 2>&1 &
wm=$!
viewer=''
cleanup() {
   if [[ -n ${viewer} ]]; then
      kill "${viewer}" 2>/dev/null || true
   fi
   kill "${wm}" 2>/dev/null || true
}
trap cleanup EXIT
trap 'find "${photos}" -type f -print' ERR
sleep 0.6

launch() {
   if [[ -n ${viewer} ]]; then
      kill "${viewer}" 2>/dev/null || true
      wait "${viewer}" || true
   fi
   "${build_dir}/src/ggaze" "${1}" &
   viewer=$!
   local win
   win="$(timeout 20 xdotool search --sync --onlyvisible --limit 1 \
      --pid "${viewer}")"
   timeout 10 xdotool windowactivate --sync "${win}" mousemove 3 3
   sleep 1.6
}

press() {
   xdotool key --clearmodifiers --delay 175 "$@"
   sleep 0.48
}

shot() {
   sleep "${2:-0.35}"
   printf '%s  ' "${1}"
   xdotool getactivewindow getwindowname
   import -window root "${work}/screen.png"
   magick "${work}/screen.png" -strip -quality 91 "${work}/${1}.webp"
}

search_view() {
   press "${1}"
   xdotool type --delay 45 "${2}"
   shot "${3}"
   press Escape
}

if [[ -f "${work}/Mixed/03-pan.webm" ]]; then
   launch "${work}/Mixed/03-pan.webm"
   press t
   shot video-grid 2
   press t
   sleep 1
   press j bracketleft
   shot video-player
   press ctrl+s
   sleep 2
   test -s "${work}/Mixed/03-pan-frame.jpg"
   press t
   shot video-frame 2
fi
if [[ ${GGAZE_GUIDE_VIDEO_ONLY:-0} == 1 ]]; then
   exit
fi

launch "${work}/Trip"
shot folders
launch "${photos}"
press Home
shot grid
press shift+t Right Right Right Right Right Right
shot compact
press shift+t
press Home
press shift+Right shift+Right v Right Right Right shift+Right v Right
shot kept-range 3
press ctrl+shift+a Home
press slash
xdotool type 'sea ridge'
shot filter
press Return
shot filtered
press Escape
press Home
press Right Right Right Right v Right Right v Right Right v
shot marks
press ctrl+m plus plus plus
shot marked-only
press m
shot move
press Escape
search_view F10 'move to' destinations
press shift+d
shot delete
press Escape
press ctrl+m
press Escape
press minus minus minus Home
press alt+1
test -s "${photos}/Keep/01-alpine-dusk.jpg"
shot moved
press u
sleep 0.6
test -s "${photos}/01-alpine-dusk.jpg"
# Remove the empty example folder before selecting the first photo again.
rmdir "${photos}/Keep"
launch "${photos}"
press Home
press d
test -s "${photos}/.Trash/01-alpine-dusk.jpg"
shot trash
press u
sleep 0.6
test -s "${photos}/01-alpine-dusk.jpg"
shot restored
press ctrl+r
search_view F1 'batch enhance jpeg' help-batch
search_view F1 'move destinations' help-move
search_view F1 'mouse' help-mouse
search_view F10 'loupe' menu
press comma
shot settings
press ctrl+2
shot commands
press alt+1
xdotool type 'Portfolio'
press alt+f
xdotool type './Portfolio'
shot add-folder
press Escape
press alt+4
xdotool type 'Gentle light'
press alt+g
xdotool type 'gegl:exposure exposure={s:0.2:-1..1:0.1}'
shot add-preset

launch "${photos}/01-alpine-dusk.jpg"
shot large
press f
shot fullscreen
press F1
sleep 1
xdotool type 'loupe'
press ctrl+equal
shot fullscreen-help
press Escape
xdotool mousemove 550 400 click 3
shot fullscreen-menu
press Escape
xdotool mousemove 3 3
press f
press i
shot info
press i z
xdotool mousemove 767 420 click 1
press alt+bracketright alt+bracketright
shot loupe 3
xdotool mousemove 3 3
press z 0
shot zoom 3
press 0 e
shot editors
press Escape exclam
shot scripts
press Escape a
shot panel 2
press 2 l 4
shot presets 1
press x
shot restore 1
press x
press F3
shot quiet 3
press F3
sleep 3
xdotool keydown space
shot compare
xdotool mousemove 414 390
shot split
xdotool keyup space
press Right
shot unsaved
press alt+c
xdotool mousemove 3 3
press ctrl+alt+s
shot save-as 1
press Return
sleep 3
test -s "${photos}/01-alpine-dusk-enhanced.jpg"
shot copy-saved
press s
shot saved 1
press Home Right Right shift+a
shot repeat 2

launch "${photos}/05-sunset-sea.jpg"
press c a
shot crop
press Return
shot cropped 1
press r l l l l
shot straighten
press Escape bracketright
shot rotate 3

launch "${photos}/02-blue-ridge.jpg"
press v Right v Right v a 2
shot batch-preview 1
press ctrl+shift+s
shot batch
press alt+a
shot batch-done 4

test -s "${photos}/02-blue-ridge-enhanced.jpg"
launch "${work}/Camera/frame.dng"
press t
shot pair
press t
press a 2
sleep 1
press ctrl+e
press alt+p
shot raw
press Escape
launch "${photos}"
press Home minus
shot copies
