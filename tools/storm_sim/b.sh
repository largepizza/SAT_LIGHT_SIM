cmd //c "$(cygpath -w "$(dirname "$(realpath "$0")")/build.bat")" $1 $2 2>&1 | grep -v -e '^storm_sim.cpp' -e vswhere -e 'operable program' | head -30
