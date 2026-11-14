"""
Imports the synthesised sound effects (Scripts/audio/wav/SFX_*.wav, written by Scripts/audio/gen_sfx.py) as sound wave
assets under /Game/Huebox/Audio, replacing existing ones. UHueAudioSubsystem loads them by name (SFX_<Cue>,
SFX_Color_<X>); DefaultGame.ini cooks the folder.

Run headless (editor closed), after gen_sfx.py:
  "D:/Epic Games/UE_5.8/Engine/Binaries/ThirdParty/Python3/Win64/python.exe" -I Scripts/audio/gen_sfx.py
  "D:/Epic Games/UE_5.8/Engine/Binaries/Win64/UnrealEditor-Cmd.exe" "<project>/Huebox.uproject" ^
      -run=pythonscript -script="<project>/Scripts/import_audio.py" -unattended -nosplash -nullrhi
"""
import os

import unreal

FOLDER = "/Game/Huebox/Audio"
SOURCE = os.path.join(unreal.Paths.convert_relative_path_to_full(unreal.Paths.project_dir()), "Scripts", "audio", "wav")


def main():
    if not os.path.isdir(SOURCE):
        unreal.log_error("Huebox: no %s - run Scripts/audio/gen_sfx.py first" % SOURCE)
        return

    tasks = []
    for name in sorted(os.listdir(SOURCE)):
        if not (name.startswith("SFX_") and name.lower().endswith(".wav")):
            continue
        task = unreal.AssetImportTask()
        task.set_editor_property("filename", os.path.join(SOURCE, name))
        task.set_editor_property("destination_path", FOLDER)
        task.set_editor_property("destination_name", os.path.splitext(name)[0])
        task.set_editor_property("automated", True)
        task.set_editor_property("replace_existing", True)
        task.set_editor_property("save", True)
        tasks.append(task)

    unreal.AssetToolsHelpers.get_asset_tools().import_asset_tasks(tasks)

    imported = 0
    for task in tasks:
        paths = task.get_editor_property("imported_object_paths")
        if paths:
            imported += 1
        else:
            unreal.log_warning("Huebox: %s was not imported" % task.get_editor_property("filename"))
    unreal.log("Huebox: imported %d / %d sound(s) into %s" % (imported, len(tasks), FOLDER))


main()
