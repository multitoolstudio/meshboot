# PlatformIO post-build step:
#  * fail if the launcher doesn't fit its "factory" partition, less the last
#    4 KB, which hold the board descriptor (PlatformIO's own check measures
#    against the largest app partition);
#  * write one partition table per layout in partitions/ to $BUILD_DIR/layouts.
Import("env")
import csv, glob, os, subprocess

DESCRIPTOR = 4096


def factory_size(csvpath):
    for row in csv.reader(open(csvpath)):
        if row and not row[0].lstrip().startswith("#") and row[0].strip() == "factory":
            return int(row[4].strip(), 0)


def post(source, target, env):
    proj, build = env.subst("$PROJECT_DIR"), env.subst("$BUILD_DIR")
    tables = sorted(glob.glob(os.path.join(proj, "partitions", "partitions_*.csv")))
    limit = min(factory_size(t) for t in tables) - DESCRIPTOR
    app = os.path.getsize(str(target[0]))
    print(f"MeshBoot: launcher {app:,} bytes of {limit:,} ({app * 100 // limit}%)")
    if app > limit:
        env.Exit("launcher is larger than its factory partition (less the board descriptor)")
    gen = os.path.join(env.PioPlatform().get_package_dir("framework-arduinoespressif32"),
                       "tools", "gen_esp32part.py")
    os.makedirs(os.path.join(build, "layouts"), exist_ok=True)
    for t in tables:
        name = os.path.basename(t)[len("partitions_"):-len(".csv")]
        subprocess.check_call([env.subst("$PYTHONEXE"), gen, "-q", "--flash-size", "16MB", t,
                               os.path.join(build, "layouts", name + ".bin")])


env.AddPostAction("$BUILD_DIR/${PROGNAME}.bin", post)
