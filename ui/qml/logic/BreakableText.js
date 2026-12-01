.pragma library

// Where wrapped text that holds a path or a system error may break: a path
// between its folders, never inside a folder's name, and an error code such
// as "(os error 13)" never at all; or where a path's lines end, to show its
// structure. The text shown carries characters that
// only shape its lines; its accessible name, its tooltip and what is copied
// keep the text as it is (plainText gives it back).

const zeroWidthSpace = "\u200b"
const wordJoiner = "\u2060"
const noBreakSpace = "\u00a0"

// A name kept on one line: its spaces no-break spaces, and a word joiner
// after each hyphen or dash, after which a line may otherwise break.
function unbreakable(name) {
    return name.replace(/ /g, noBreakSpace).replace(/[-\u2010\u2012\u2013\u2014]/g, "$&" + wordJoiner)
}

// A path whose lines break only between folders: a zero-width space after
// each slash is a break point, and each name that `fits` on a line (called
// with the name and its slash) is kept whole ("…/2005 - Small"
// broke before "Hours"). A name wider than the line breaks between its
// words.
function breakablePath(path, fits) {
    return String(path || "").split("/").map(function(name) {
        return fits(name + "/") ? unbreakable(name) : name
    }).join("/" + zeroWidthSpace)
}

// A path on lines that show where its names start, for a label `width`
// wide, with `advance` the width of a text in the label's font: a list of
// lines, each its `text` and whether it is a `continuation`, the further
// line of a name too wide for one, which starts `indent` in from the
// label's edge, so it reads as that name's and not as a folder of its own
// ("Considerably Long Name/" read as one). A path that fits stays on one
// line. Otherwise each line holds whole folders, as many as fit; a folder
// wider than a line takes lines of its own, breaking between its words,
// and the next folder starts a fresh line; and the file's name, the last
// name, starts a line of its own at the label's edge. Wrapping alone ran a
// folder's tail and the next folder onto one line, and started the file's
// name halfway along the last ("…Recorded/05 - Far Shore.flac"), which
// left the reader to trace the slashes. The lines' texts give the path
// back, but for the characters that only shape them (plainText).
function structuredPath(path, width, advance, indent) {
    const text = String(path || "")
    const fits = function(part) { return advance(part) <= width }
    if (text.length === 0 || !(width > 0) || fits(text)) {
        return [{ text: breakablePath(text, fits), continuation: false }]
    }
    const names = text.split("/")
    let last = names.pop()
    if (last.length === 0 && names.length > 0) {
        // A folder's path that ends in its slash.
        last = names.pop() + "/"
    }
    const groups = []
    let group = []
    for (let i = 0; i < names.length; ++i) {
        const folder = names[i] + "/"
        if (fits(group.join("") + folder)) {
            group.push(folder)
            continue
        }
        if (group.length > 0) {
            groups.push(group)
            group = []
        }
        if (fits(folder)) {
            group.push(folder)
        } else {
            groups.push([folder])
        }
    }
    if (group.length > 0) {
        groups.push(group)
    }
    groups.push([last])
    const lines = []
    const rest = Math.max(1, width - indent)
    for (let i = 0; i < groups.length; ++i) {
        if (groups[i].length === 1 && !fits(groups[i][0])) {
            const parts = nameLines(groups[i][0], width, rest, advance)
            for (let p = 0; p < parts.length; ++p) {
                lines.push({ text: parts[p], continuation: p > 0 })
            }
            continue
        }
        // A name that fits is kept whole, and a line may still break after
        // a slash, should Qt's layout measure a line wider than `advance`
        // did.
        lines.push({
            text: groups[i].map(function(name) { return unbreakable(name) }).join(zeroWidthSpace),
            continuation: false
        })
    }
    return lines
}

// `name`, too wide for a line, on lines `first` wide and then `rest`, with
// `advance` the width of a text: as many of its words as fit on each, a
// word ending after a space or a hyphen or dash, as where Qt breaks a line,
// and a word wider than a line split where it must. A line keeps the
// spaces it ends with, so its lines give the name back.
function nameLines(name, first, rest, advance) {
    const lines = []
    const fitsLine = function(part) {
        return advance(part.replace(/ +$/, "")) <= (lines.length === 0 ? first : rest)
    }
    const words = name.match(/[^ \-\u2010\u2012-\u2014]*[-\u2010\u2012-\u2014]* */g)
        .filter(function(word) { return word.length > 0 })
    let line = ""
    for (let i = 0; i < words.length; ++i) {
        if (fitsLine(line + words[i])) {
            line += words[i]
            continue
        }
        if (line.length > 0) {
            lines.push(line)
            line = ""
        }
        // A word wider than a line: as many of its characters as fit on
        // each, at least one.
        let chars = Array.from(words[i])
        while (chars.length > 0 && !fitsLine(chars.join(""))) {
            let count = 1
            while (count < chars.length && fitsLine(chars.slice(0, count + 1).join(""))) {
                ++count
            }
            lines.push(chars.slice(0, count).join(""))
            chars = chars.slice(count)
        }
        line = chars.join("")
    }
    if (line.length > 0) {
        lines.push(line)
    }
    return lines
}

// A path in a message: from a slash, or "~/", at the start of a word or
// after an opening bracket or quote, to the next line, double quote, or
// colon, comma, semicolon or full stop before a space or the text's end.
// Its names may hold spaces and apostrophes.
const messagePath = /(^|[\s(\[\u201c\u2018"'])(~?\/(?:[^\n"\u201c\u201d:,;.]|[:,;.](?!\s|$))*)/g
// A system error's code, as Rust gives it.
const osError = /\(os error (\d+)\)/g

// A message whose lines break inside a path only between its folders (see
// breakablePath), and never inside an error code such as "(os error 13)"
// ("13)" was alone on a line). A path is not broken right after its
// first slash: the space before it is the break.
function breakableMessage(text, fits) {
    return String(text || "")
        .replace(messagePath, function(match, before, path) {
            const trimmed = path.replace(/\s+$/, "")
            return before + breakablePath(trimmed, fits).replace("/" + zeroWidthSpace, "/")
                + path.substring(trimmed.length)
        })
        .replace(osError, "(os" + noBreakSpace + "error" + noBreakSpace + "$1)")
}

// Text as it was before breakablePath, breakableMessage or a line of
// structuredPath, for the clipboard.
function plainText(text) {
    return String(text || "").split(zeroWidthSpace).join("").split(wordJoiner).join("")
        .replace(/\u00a0/g, " ")
}
