# contact sheet of the previews: sheet.sh <run dir> <side|top> <first> <step> <count> <columns> <tile width>
d=$1; f=(); for ((n=0;n<$5;n++)); do i=$(printf %04d $(( $3 + n*$4 ))); [ -f $d/$2_$i.ppm ] && f+=("$d/$2_$i.ppm"); done
magick montage -label '%t' "${f[@]}" -tile ${6}x -geometry ${7}x+4+4 -background '#222' -fill white $d/sheet_$2.png
