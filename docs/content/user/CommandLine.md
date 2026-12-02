# User Handbook - Command Line

## Desktop shell

The `eglantine` executable opens the GPUI desktop shell. Keep the bundled `cores/` folder (`eglantine_nx1`, `eglantine_nx2`, `eglantine_dolphin`) beside it so it can launch games.

- `-g <path>` or `--game <path>` opens a game at startup.
- `-f` or `--fullscreen` opens the shell fullscreen.
- `-u <index>` or `--user <index>` selects a user profile from `0` to `7` for the launch.
- `--safe-theme` opens the shell with the built-in theme for the current session. See the [theme guide](GpuiThemes.md#safe-recovery).

## Core worker launches

Run `eglantine --core-worker nx1 <path>` or `eglantine --core-worker nx1 --game <path>` to start a Switch 1 or classic Game Boy game directly without opening the GPUI shell. Its default `--core auto` routes confirmed Switch 2 titles to `--core-worker nx2`. Use `--core nx1` or `--core nx2` to choose the core for a Switch title explicitly. You can also launch `eglantine --core-worker nx2 <path>` directly for Switch 2 titles (`--core auto` and `--core nx2`), or `eglantine --core-worker dolphin -g <path>` for GameCube/Wii titles.

The `nx1` and `nx2` core workers support these options:

- `-c <path>` or `--config <path>` loads an alternate configuration.
- `-f` or `--fullscreen` starts gameplay fullscreen.
- `-g <path>` or `--game <path>` supplies the game path.
- `-u <index>` or `--user <index>` selects a user profile from `0` to `7`.
- `-m <connection>` or `--multiplayer <connection>` joins a room using `nickname[:password]@address[:port]`.
- `-p <args>` or `--program=<args>` passes arguments to the emulated program.
- `-i <name>` or `--input-profile <name>` loads an input profile for the first player.
- `-d` or `--debug` enables the GDB stub on its configured port. Use `--debug=<port>` to override the port.
- `-n` or `--null-render` selects the Null renderer.
- `-s` or `--singlecore` forces single-core emulation.
- `-x <filter>` or `--filter <filter>` sets the log filter.
- `-h` or `--help` displays usage, including NUP archive commands. `-v` or `--version` prints the build version.

## Dedicated multiplayer room

Build or run `eden-room` to host a dedicated room. It supports the following options:

- `-n/--room-name`: The name of the room.
- `-d/--room-description`: The room description.
- `-s/--bind-address`: The bind address for the room.
- `-p/--port`: The port used for the room.
- `-m/--max-members`: The maximum number of players for this room.
- `-w/--password`: The password for the room.
- `-g/--preferred-game`: The preferred game for this room.
- `-i/--preferred-game-id`: The preferred game-id for this room.
- `-u/--username`: The username used for announce.
- `-t/--token`: The token used for announce.
- `-a/--web-api-url`: yuzu Web API url.
- `-b/--ban-list-file`: The file for storing the room ban list.
- `-l/--log-file`: The file for storing the room log.
- `-h/--help`: Display this help and exit.
- `-v/--version`: Output version information and exit.
