"""Copy Qt's upstream attribution metadata and original notice texts for a bundle."""

import json
from pathlib import Path
import re
import shutil
import sys


def main():
    inventory, destination, *source_directories = sys.argv[1:]
    roots = [Path(directory).resolve() for directory in source_directories]
    target = Path(destination)
    target.mkdir(parents=True, exist_ok=True)
    entries = json.loads(Path(inventory).read_text(encoding='utf-8'))
    summary = [
        '# Qt 上游第三方版权与许可证通知', '',
        '按本次对应 Qt 源码的 qt_attribution.json 自动收集；这是完整源码通知的超集，',
        '包含未部署的平台、示例、测试和构建工具，不声称这些部分全部进入 Windows 应用。',
        '实际部署的 Qt DLL/插件/QML 以运行包文件清单为准；同目录保留原始通知文本。', ''
    ]
    public_inventory = []
    for index, entry in enumerate(entries):
        identifier = re.sub(r'[^A-Za-z0-9._-]', '_', entry['Id'])
        folder = target / f'{index:03d}-{identifier}'
        folder.mkdir()
        files = list(entry.get('LicenseFiles', []))
        if entry.get('LicenseFile'):
            files.append(entry['LicenseFile'])
        if entry.get('CopyrightFile'):
            files.append(entry['CopyrightFile'])
        references = []
        for number, name in enumerate(files):
            source = Path(name).resolve()
            if not any(source.is_relative_to(root) for root in roots):
                raise ValueError(f'Notice outside the matching Qt source: {source}')
            output = folder / f'{number:02d}-{source.name}'
            shutil.copyfile(source, output)
            references.append(output.relative_to(target).as_posix())
        public = {key: entry.get(key, '') for key in (
            'Id', 'Name', 'Version', 'Copyright', 'License', 'LicenseId',
            'Homepage', 'QtUsage', 'QtParts', 'QDocModule')}
        public['NoticeFiles'] = references
        public_inventory.append(public)
        summary.extend([f'## {entry["Name"]}', '', entry.get('Copyright', ''), '',
                        f'License: {entry["License"]}', '', entry.get('QtUsage', ''), ''])
        summary.extend(f'- [{name}]({name})' for name in references)
        summary.append('')
    (target / 'README.md').write_text('\n'.join(summary), encoding='utf-8')
    (target / 'inventory.json').write_text(
        json.dumps(public_inventory, ensure_ascii=False, indent=2) + '\n', encoding='utf-8')
    print(f'Qt third-party notices: {len(entries)} entries')


if __name__ == '__main__':
    main()
