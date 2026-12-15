.pragma library

function urlToLocalPath(urlValue) {
    if (urlValue === undefined || urlValue === null) {
        return ""
    }
    let text = String(urlValue)
    if (text.length === 0 || text === "undefined" || text === "null") {
        return ""
    }
    if (text.startsWith("QUrl(\"") && text.endsWith("\")")) {
        text = text.substring(6, text.length - 2)
    }
    if (text.indexOf("file://") !== 0) {
        return text
    }
    try {
        return decodeURIComponent(text.replace(/^file:\/\//, ""))
    } catch (error) {
        // Keep byte escapes for the backend when the path is not UTF-8.
        return text
    }
}

function pathFromAnyUrl(urlValue) {
    let text = (urlValue || "").toString()
    if (text.length === 0) {
        return ""
    }
    if (text.startsWith("QUrl(\"") && text.endsWith("\")")) {
        text = text.substring(6, text.length - 2)
    }
    const coversPrefix = "image://covers/"
    const localPath = text.indexOf("file://") === 0
        ? urlToLocalPath(text)
        : (text.indexOf(coversPrefix) === 0 ? text.substring(coversPrefix.length) : text)
    const queryIndex = localPath.indexOf("?")
    const fragmentIndex = localPath.indexOf("#")
    let endIndex = localPath.length
    if (queryIndex >= 0) {
        endIndex = Math.min(endIndex, queryIndex)
    }
    if (fragmentIndex >= 0) {
        endIndex = Math.min(endIndex, fragmentIndex)
    }
    const path = endIndex < localPath.length ? localPath.substring(0, endIndex) : localPath
    if (text.indexOf(coversPrefix) !== 0) {
        return path
    }
    try {
        return decodeURIComponent(path)
    } catch (error) {
        return path
    }
}

function folderDialogPath(dialogObj) {
    if (!dialogObj) {
        return ""
    }
    const candidates = [dialogObj.folder, dialogObj.selectedFolder, dialogObj.currentFolder]
    for (let i = 0; i < candidates.length; ++i) {
        const pathValue = urlToLocalPath(candidates[i])
        if (pathValue.length > 0) {
            return pathValue
        }
    }
    return ""
}

function fileDialogPaths(dialogObj) {
    if (!dialogObj) {
        return []
    }
    const paths = []
    const candidates = [
        dialogObj.files,
        dialogObj.selectedFiles,
        dialogObj.currentFiles,
        dialogObj.file,
        dialogObj.selectedFile,
        dialogObj.currentFile
    ]
    for (let i = 0; i < candidates.length; ++i) {
        const candidate = candidates[i]
        if (candidate === undefined || candidate === null) {
            continue
        }
        if (candidate.length !== undefined && typeof candidate !== "string") {
            for (let j = 0; j < candidate.length; ++j) {
                const pathValue = urlToLocalPath(candidate[j])
                if (pathValue.length > 0) {
                    paths.push(pathValue)
                }
            }
            if (paths.length > 0) {
                return paths
            }
            continue
        }
        const pathValue = urlToLocalPath(candidate)
        if (pathValue.length > 0) {
            paths.push(pathValue)
        }
    }
    return paths
}

function droppedExternalPaths(drop) {
    if (!drop) {
        return []
    }
    const paths = []
    const urls = drop.urls || []
    for (let i = 0; i < urls.length; ++i) {
        const pathValue = pathFromAnyUrl(urls[i])
        if (pathValue.length > 0 && paths.indexOf(pathValue) < 0) {
            paths.push(pathValue)
        }
    }
    if (paths.length > 0) {
        return paths
    }
    if (drop.hasText && (drop.text || "").length > 0) {
        const lines = (drop.text || "").split(/\r?\n/)
        for (let i = 0; i < lines.length; ++i) {
            const pathValue = urlToLocalPath(lines[i])
            if (pathValue.length > 0 && paths.indexOf(pathValue) < 0) {
                paths.push(pathValue)
            }
        }
    }
    return paths
}

// The name of the folder that holds the file at `pathValue`, a local path
// or a file URL: "Album A" for "/music/Artist A/Album A/02.flac"; empty
// for a file at the root or a path without a folder.
// Whether `title` is only the file's own name, with or without its
// extension: the title a track without a title tag is given (its queue
// row's, or the bridge's fallback), not a tag.
function isFileNameTitle(title, pathValue) {
    const text = String(title || "").trim()
    const parts = urlToLocalPath(String(pathValue || "").trim()).replace(/\\/g, "/").split("/")
        .filter(part => part.length > 0)
    if (text.length === 0 || parts.length === 0) {
        return false
    }
    const name = parts[parts.length - 1]
    const dot = name.lastIndexOf(".")
    return text === name || (dot > 0 && text === name.slice(0, dot))
}

function containingFolderName(pathValue) {
    const parts = urlToLocalPath(String(pathValue || "").trim()).replace(/\\/g, "/").split("/")
        .filter(part => part.length > 0)
    return parts.length >= 2 ? parts[parts.length - 2] : ""
}
