#!/usr/bin/env python3
"""Build NbtLiveData iDrive plugin resources (XML, manifest, text/image zips) and validate XML unique IDs.
Usage: python3 make_diag_resources.py <output-dir>
"""
from pathlib import Path
import shutil
import sys
import zipfile
import xml.etree.ElementTree as ET

LANGUAGES = ['de', 'en-UK', 'en-US', 'es-US', 'es-ES', 'fr-FR', 'fr-CA', 'it', 'pt', 'ru']

TEXTS_PL = {
    1: 'Live Data & Diagnostyka',
    11: 'Silnik (Obroty / Temp / Boost)',
    12: 'Diesel / DPF / Wtryski',
    13: 'Benzyna (STFT / LTFT / Zaplon)',
    14: 'Skrzynia EGS / xDrive',
    15: 'Akumulator / IBS',
    16: 'Bledy ECU (DTC)',
    17: 'Info / Ochrona',
    18: 'Skanuj bledy teraz',
    19: 'Kasuj bledy (tylko postoj)',
}


def validate_xml_unique_ids(xml_path: Path) -> int:
    tree = ET.parse(xml_path)
    root = tree.getroot()
    app = root.find('.//pluginApp')
    if app is None:
        raise ValueError(f'Missing <pluginApp> in {xml_path}')
    if app.attrib.get('applicationType') != 'OnlineServices':
        raise ValueError(f'Expected applicationType="OnlineServices", got {app.attrib.get("applicationType")!r}')
    seen = {}
    for el in root.iter():
        if el.tag == 'property':
            continue
        eid = el.attrib.get('id')
        if eid is not None:
            if eid in seen:
                raise ValueError(f'Duplicate XML id={eid!r} on <{el.tag}> (already on <{seen[eid]}>)')
            seen[eid] = el.tag
    return len(seen)


def main() -> int:
    if len(sys.argv) != 2:
        raise SystemExit('Usage: make_diag_resources.py <output-dir>')
    source = Path(__file__).resolve().parent
    output = Path(sys.argv[1]).resolve()
    output.mkdir(parents=True, exist_ok=True)

    xml_path = source / 'NbtLiveData.xml'
    manifest_path = source / 'NbtLiveData.manifest'

    id_count = validate_xml_unique_ids(xml_path)
    ET.parse(manifest_path)

    shutil.copyfile(xml_path, output / 'NbtLiveData.xml')
    shutil.copyfile(manifest_path, output / 'NbtLiveData.manifest')

    with zipfile.ZipFile(output / 'NbtLiveData_ALL_Texts.zip', 'w', zipfile.ZIP_DEFLATED) as archive:
        for language in LANGUAGES:
            body = '100000=' + language + '\n' + ''.join('%d=%s\n' % (k, v) for k, v in sorted(TEXTS_PL.items()))
            archive.writestr(language + '.txt', body)

    with zipfile.ZipFile(output / 'NbtLiveData_ALL_Images.zip', 'w'):
        pass

    print(f'NbtLiveData resources created in {output} ({id_count} unique XML IDs, {len(LANGUAGES)} languages)')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
