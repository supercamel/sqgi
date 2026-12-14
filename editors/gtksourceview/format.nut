// Shared GtkSourceView adapter. argv names an executable and optional arguments;
// it is passed directly to Gio.Subprocess, never through a shell.
local Gio = import("Gio")

// Gtk's line index and Squirrel string indices both count UTF-8 bytes.
// Anchor each end of the selection to the same text on the same line.
local function line_text(buffer, line) {
    local first = buffer.get_start_iter()
    first.set_line(line)
    local last = first.copy()
    if (!last.ends_line()) last.forward_to_line_end()
    return buffer.get_text(first, last, true)
}

local function position(buffer, mark) {
    local it = buffer.get_iter_at_mark(mark), line = it.get_line()
    return { line = line, index = it.get_line_index(), text = line_text(buffer, line) }
}

local function restore(buffer, pos) {
    local text = line_text(buffer, pos.line), i = 0, j = 0
    while (j < text.len()) {
        if (i < pos.text.len() && pos.text[i] == text[j]) {
            if (i == pos.index) break
            ++i
            ++j
        } else if (text[j] == ' ' || text[j] == '\t') {
            ++j
        } else if (i < pos.index && (pos.text[i] == ' ' || pos.text[i] == '\t')) {
            ++i
        } else break
    }
    local it = buffer.get_start_iter()
    it.set_line(pos.line)
    it.set_line_index(j)
    return it
}

async function format_buffer(buffer, argv, tab_size = 4, insert_spaces = true) {
    local before = buffer.get_text(buffer.get_start_iter(), buffer.get_end_iter(), true)
    local command = clone argv
    command.append("--indent")
    command.append(tab_size.tostring())
    if (!insert_spaces) command.append("--tabs")
    local child = Gio.Subprocess.new(command,
        Gio.SubprocessFlags.stdin_pipe | Gio.SubprocessFlags.stdout_pipe | Gio.SubprocessFlags.stderr_pipe)
    local result = await child.communicate_utf8_async(before, null)
    if (!child.get_successful()) throw "sqgifmt: " + result[1]
    local current = buffer.get_text(buffer.get_start_iter(), buffer.get_end_iter(), true)
    if (current != before) throw "Buffer changed while formatting; result discarded"
    if (result[0] != before) {
        local cursor = position(buffer, buffer.get_insert())
        local anchor = position(buffer, buffer.get_selection_bound())
        buffer.begin_user_action()
        // Delete/insert supports one undo action in GtkSourceView.
        buffer.delete(buffer.get_start_iter(), buffer.get_end_iter())
        buffer.insert(buffer.get_start_iter(), result[0], -1)
        buffer.select_range(restore(buffer, cursor), restore(buffer, anchor))
        buffer.end_user_action()
    }
    return result[0] != before
}
return { format_buffer = format_buffer }
