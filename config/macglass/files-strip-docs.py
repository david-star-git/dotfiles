#!/usr/bin/env python3
"""macglass-files: remove author and other metadata from documents.

Usage: files-strip-docs.py PATH...   (files, or folders which are walked recursively)

Handles PDF (exiftool + qpdf, so the old data is really gone), Word, Excel and
PowerPoint (OOXML), OpenDocument and SVG. Prints one line per file:
  MGSTRIP <path>            cleaned
  MGSKIP <path>: <reason>   left as it was
Standard library only, so nothing but python3 is needed for everything except PDF.
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile
import zipfile

OOXML = {".docx", ".docm", ".dotx", ".dotm", ".xlsx", ".xlsm", ".xltx", ".xltm",
         ".pptx", ".pptm", ".potx", ".potm", ".ppsx", ".ppsm"}
ODF = {".odt", ".ods", ".odp", ".odg", ".odf", ".ott", ".ots", ".otp", ".otg"}

CORE = ('<?xml version="1.0" encoding="UTF-8" standalone="yes"?>\n'
        '<cp:coreProperties xmlns:cp="http://schemas.openxmlformats.org/package/2006/metadata/core-properties" '
        'xmlns:dc="http://purl.org/dc/elements/1.1/" xmlns:dcterms="http://purl.org/dc/terms/" '
        'xmlns:dcmitype="http://purl.org/dc/dcmitype/" '
        'xmlns:xsi="http://www.w3.org/2001/XMLSchema-instance"/>')
APP = ('<?xml version="1.0" encoding="UTF-8" standalone="yes"?>\n'
       '<Properties xmlns="http://schemas.openxmlformats.org/officeDocument/2006/extended-properties" '
       'xmlns:vt="http://schemas.openxmlformats.org/officeDocument/2006/docPropsVTypes"/>')
CUSTOM = ('<?xml version="1.0" encoding="UTF-8" standalone="yes"?>\n'
          '<Properties xmlns="http://schemas.openxmlformats.org/officeDocument/2006/custom-properties" '
          'xmlns:vt="http://schemas.openxmlformats.org/officeDocument/2006/docPropsVTypes"/>')
ODF_META = ('<?xml version="1.0" encoding="UTF-8"?>\n'
            '<office:document-meta xmlns:office="urn:oasis:names:tc:opendocument:xmlns:office:1.0" '
            'office:version="1.3"><office:meta/></office:document-meta>')

# comment and tracked change authors inside the document parts
OOXML_SUBS = [
    (re.compile(rb'(\bw:author=")[^"]*(")'), rb'\1Author\2'),
    (re.compile(rb'(\bw:initials=")[^"]*(")'), rb'\1\2'),
    (re.compile(rb"<author>[^<]*</author>"), rb"<author>Author</author>"),
    (re.compile(rb'(<p:cmAuthor\b[^>]*?\bname=")[^"]*(")'), rb"\1Author\2"),
    (re.compile(rb'(<p:cmAuthor\b[^>]*?\binitials=")[^"]*(")'), rb"\1\2"),
    (re.compile(rb'(\bdisplayName=")[^"]*(")'), rb"\1Author\2"),
]
OOXML_PART = re.compile(r"^(word/|xl/|ppt/).*\.xml$")


def walk(paths):
    for p in paths:
        if os.path.isdir(p) and not os.path.islink(p):
            for root, dirs, files in os.walk(p):
                dirs[:] = [d for d in dirs if not os.path.islink(os.path.join(root, d))]
                for f in sorted(files):
                    yield os.path.join(root, f)
        elif os.path.isfile(p):
            yield p


def replace_file(path, tmp):
    st = os.stat(path)
    shutil.copymode(path, tmp)
    os.utime(tmp, ns=(st.st_atime_ns, st.st_mtime_ns))
    os.replace(tmp, path)


def tmp_name(path):
    d, b = os.path.split(path)
    return os.path.join(d, "." + b + ".mgstrip")


def rewrite_zip(path, fixer):
    tmp = tmp_name(path)
    try:
        with zipfile.ZipFile(path) as zin, zipfile.ZipFile(tmp, "w") as zout:
            for item in zin.infolist():
                data = fixer(item.filename, zin.read(item))
                if data is None:
                    continue
                zi = zipfile.ZipInfo(item.filename, date_time=item.date_time)
                zi.compress_type = item.compress_type
                zi.external_attr = item.external_attr
                zout.writestr(zi, data)
        replace_file(path, tmp)
    except BaseException:
        if os.path.exists(tmp):
            os.unlink(tmp)
        raise


def fix_ooxml(name, data):
    if name == "docProps/core.xml":
        return CORE.encode()
    if name == "docProps/app.xml":
        return APP.encode()
    if name == "docProps/custom.xml":
        return CUSTOM.encode()
    if OOXML_PART.match(name):
        for rx, rep in OOXML_SUBS:
            data = rx.sub(rep, data)
    return data


def fix_odf(name, data):
    if name == "meta.xml":
        return ODF_META.encode()
    if name in ("content.xml", "styles.xml"):
        data = re.sub(rb"<dc:creator>[^<]*</dc:creator>", rb"<dc:creator>Author</dc:creator>", data)
        data = re.sub(rb"<meta:creator-initials>[^<]*</meta:creator-initials>",
                      rb"<meta:creator-initials></meta:creator-initials>", data)
    return data


def strip_svg(path):
    with open(path, "rb") as f:
        old = f.read()
    new = re.sub(rb"<metadata\b.*?</metadata>\s*", b"", old, flags=re.S)
    new = re.sub(rb"<!--.*?-->\s*", b"", new, flags=re.S)
    tmp = tmp_name(path)
    with open(tmp, "wb") as f:
        f.write(new)
    replace_file(path, tmp)


def strip_pdf(path):
    if shutil.which("qpdf") is None:
        return "install qpdf (a PDF keeps the old data unless it is rewritten)"
    if shutil.which("exiftool") is None:
        return "install perl-image-exiftool"
    work = tempfile.mkdtemp(prefix="mgstrip-")
    try:
        a = os.path.join(work, "in.pdf")
        b = os.path.join(work, "out.pdf")
        shutil.copyfile(path, a)
        r = subprocess.run(["exiftool", "-all=", "-overwrite_original", "-P", a],
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        if r.returncode != 0:
            return "exiftool could not read it"
        # a rewrite drops the old objects that exiftool only hides
        r = subprocess.run(["qpdf", a, b], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        if r.returncode not in (0, 3) or not os.path.exists(b):
            return "qpdf could not rewrite it (encrypted?)"
        tmp = tmp_name(path)
        shutil.copyfile(b, tmp)
        replace_file(path, tmp)
    finally:
        shutil.rmtree(work, ignore_errors=True)
    return None


def main(argv):
    files = list(walk(argv))
    for path in files:
        ext = os.path.splitext(path)[1].lower()
        try:
            err = None
            if ext == ".pdf":
                err = strip_pdf(path)
            elif ext in OOXML:
                rewrite_zip(path, fix_ooxml)
            elif ext in ODF:
                rewrite_zip(path, fix_odf)
            elif ext == ".svg":
                strip_svg(path)
            else:
                continue
        except Exception as e:  # keep going with the other files
            err = "%s: %s" % (type(e).__name__, e)
        if err is None:
            print("MGSTRIP " + path, flush=True)
        else:
            print("MGSKIP %s: %s" % (path, err), flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
