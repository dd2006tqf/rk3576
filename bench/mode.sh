#!/bin/sh
# On the OK3576-C board. Switch the foreground UI and its next boot target together.
set -eu
case "${1:-}" in
  pixel) next=iv-pixel.service; previous=iv-capture-ui.service ;;
  capture) next=iv-capture-ui.service; previous=iv-pixel.service ;;
  *) echo 'mode.sh pixel | capture' >&2; exit 2 ;;
esac
systemctl daemon-reload
if ! systemctl is-active --quiet "$next"; then
    systemctl stop "$previous"
    if ! systemctl start "$next" || ! sleep 6 || ! systemctl is-active --quiet "$next"; then
        systemctl stop "$next"
        systemctl start "$previous"
        echo "Unable to start $next, returned to $previous" >&2
        exit 1
    fi
fi
systemctl enable "$next"
systemctl disable "$previous"
systemctl show -p MainPID -p ActiveState -p NRestarts "$next"
