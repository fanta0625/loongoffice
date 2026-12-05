"""Builds a minimal OFD sample with a cross-page link and an embedded attachment.

The result is a variant of the four page teaching plan sample: page 0 object 4
gets a cross-page Goto destination, object 5 gets an attachment action.
"""
import os
import re
import shutil
import sys
import zipfile

src = "/tmp/ofdsample"
out = "/tmp/ofd-linked-build"
variant = sys.argv[1] if len(sys.argv) > 1 else "links"
with_attachment = variant == "attachment"
self_link = variant == "self"
targets = {
    "attachment": "/tmp/deferred-edit-links.ofd",
    "self": "/tmp/deferred-edit-self.ofd",
}
target = targets.get(variant, "/tmp/deferred-edit-links-a.ofd")

if os.path.isdir(out):
    shutil.rmtree(out)
shutil.copytree(src, out)

# Page IDs of the four page sample: 1, 140, 239, 373. The self variant links
# page 1 to itself, which is the case where the destination anchor is inserted
# into the page that is being converted.
destination = "1" if self_link else "140"
goto = ('<ofd:Actions><ofd:Action Event="Click"><ofd:Goto>'
        '<ofd:Dest PageID="%s" Type="Fit"/></ofd:Goto></ofd:Action></ofd:Actions>' % destination)
attach = ('<ofd:Actions><ofd:Action Event="Click">'
          '<ofd:GotoA AttachID="900"/></ofd:Action></ofd:Actions>')

content_path = os.path.join(out, "Doc_0/Pages/Page_0/Content.xml")
with open(content_path, encoding="utf-8") as handle:
    content = handle.read()
for object_id, extra in (("4", goto), ("5", attach if with_attachment else "")):
    if not extra:
        continue
    pattern = re.compile(r'(<ofd:TextObject ID="%s"[^>]*>.*?)</ofd:TextObject>' % object_id, re.S)
    content, count = pattern.subn(lambda m: m.group(1) + extra + "</ofd:TextObject>", content,
                                  count=1)
    assert count == 1, object_id
with open(content_path, "w", encoding="utf-8") as handle:
    handle.write(content)

if with_attachment:
    os.makedirs(os.path.join(out, "Doc_0/Attachments"), exist_ok=True)
    with open(os.path.join(out, "Doc_0/Attachments/Attachments.xml"), "w",
              encoding="utf-8") as handle:
        handle.write('<?xml version="1.0" encoding="UTF-8"?>\n'
                     '<ofd:Attachments xmlns:ofd="http://www.ofdspec.org/2016">'
                     '<ofd:Attachment ID="900" Name="ofd-link.txt">'
                     '<ofd:FileLoc>ofd-link.txt</ofd:FileLoc>'
                     '</ofd:Attachment></ofd:Attachments>\n')
    with open(os.path.join(out, "Doc_0/Attachments/ofd-link.txt"), "w",
              encoding="utf-8") as handle:
        handle.write("deferred OFD edit link target\n")
    document_path = os.path.join(out, "Doc_0/Document.xml")
    with open(document_path, encoding="utf-8") as handle:
        document = handle.read()
    # Attachments are referenced from the Document element, not from CommonData.
    document, count = re.subn(r'</ofd:Pages>',
                              '</ofd:Pages>'
                              '<ofd:Attachments>Attachments/Attachments.xml</ofd:Attachments>',
                              document, count=1)
    assert count == 1
    with open(document_path, "w", encoding="utf-8") as handle:
        handle.write(document)

with zipfile.ZipFile(target, "w", zipfile.ZIP_DEFLATED) as archive:
    for root, _, files in os.walk(out):
        for name in sorted(files):
            full = os.path.join(root, name)
            archive.write(full, os.path.relpath(full, out))
print("wrote", target, os.path.getsize(target))
