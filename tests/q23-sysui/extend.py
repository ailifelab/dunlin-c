"""仅扩展私有宿主，复用原有配置快照与生产回调。"""
from pathlib import Path
import sys
path=Path(sys.argv[1])
folder=Path(__file__).parent
source=path.read_text().replace('struct Provider:Equatable {','struct Provider:Equatable {\n  var name="Fixture"').replace('let store=State(),draft=Provider(),original=Provider()', 'let store=State(),original=Provider(); var draft=Provider()')
vault=(folder/'Vault.swift').read_text()
setup=vault[vault.index('    let dir='):vault.index('    let id=')]
start=source.index('  func test() async {')
end=source.index('\n  }\n}\n@main struct Test',start)
body=(folder/'Race.swift').read_text().replace('// 私有配置初始化',setup)
path.write_text(source[:start]+body+source[end:])
