// DialogueBacklog: where the transcript and the settings live (mod storage, docs/mod_storage.md).
//   transcripts  <game>\mods\data\DialogueBacklog\logs\dialogue_log_chN.txt
//   settings     <game>\mods\config\DialogueBacklog.ini
// Older versions kept both in the game's save folder (%LOCALAPPDATA%\DELTARUNE\, inside the Wine
// prefix under Proton). Those files are moved once, the first time the new one is missing.
// Without ModHost's modloader_* functions (older loader) both stay in the save folder.

// Once per launch: ask ModHost for the folders. An older loader's compiler doesn't know these
// names and compiles them as variable calls, which throw; ModHost returns "" when it couldn't open
// the folders to GML. Either way "" means "use the save folder, as before".
function scr_drbacklog_storage()
{
    if (variable_global_exists("drbacklog_logdir"))
        return;
    var _log = "", _cfg = "";
    try
    {
        _log = modloader_log_dir("DialogueBacklog");
        _cfg = modloader_config_path("DialogueBacklog");
    }
    catch (_err)
    {
        _log = "";
        _cfg = "";
    }
    global.drbacklog_logdir = is_string(_log) ? _log : "";
    global.drbacklog_cfg = (is_string(_cfg) && _cfg != "") ? _cfg : "";
}

// Move an old save-folder file to its new place, once: only if the old one exists and the new one
// doesn't. Returns the path to use: the new one, or the old one if the copy failed (nothing lost).
function scr_drbacklog_migrate(_old, _new)
{
    if (_new == "" || _new == _old)
        return _old;
    if (file_exists(_new) || !file_exists(_old))
        return _new;
    file_copy(_old, _new);
    if (!file_exists(_new))
        return _old;
    file_delete(_old);
    return _new;
}

// Settings file (keys: [keys] open=<virtual-key code>).
function scr_drbacklog_ini()
{
    scr_drbacklog_storage();
    return scr_drbacklog_migrate("dialogue_backlog.ini", global.drbacklog_cfg);
}
