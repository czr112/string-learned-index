from pathlib import Path
import hashlib,json
P=Path(__file__).resolve().parent
files=list((P/'source').rglob('*'))+list((P/'tests').glob('*.cpp'))+list((P/'adapter').glob('*.cpp'))+list((P/'adapter').glob('*.hpp'))+[P/'adapter/CMakeLists.txt']
files=[f for f in files if f.is_file() and f.name!='adapter_identity.hpp']
lock={str(f.relative_to(P)).replace('\\','/'):hashlib.sha256(f.read_bytes()).hexdigest() for f in files}
lock_id=hashlib.sha256(json.dumps(lock,sort_keys=True,separators=(',',':')).encode()).hexdigest()
adapter_hash=hashlib.sha256((P/'adapter/f2_adapter.cpp').read_bytes()+(P/'adapter/f2_adapter.hpp').read_bytes()).hexdigest()
frozen_hash=hashlib.sha256((P/'adapter/frozen_f2_adapter.hpp').read_bytes()).hexdigest()
(P/'SOURCE_LOCK.json').write_text(json.dumps({'id':lock_id,'files':lock},indent=2)+'\n',encoding='utf-8')
(P/'adapter/adapter_identity.hpp').write_text('#pragma once\n#define F2_INTEGRATION_SOURCE_LOCK "'+lock_id+'"\n#define F2_INTEGRATION_ADAPTER_SHA "'+adapter_hash+'"\n#define BM_MODEL_COMMIT "3894c767338a865d2920ba5e21283827fea1d803"\n#define BM_TX_CORE_SHA256 F2_INTEGRATION_SOURCE_LOCK\n#define BM_TX_ADAPTER_SHA256 "'+frozen_hash+'"\n',encoding='utf-8')
checks=['# Generated immutable source bindings. No timing or version probes.']
for path,h in lock.items():
    path=path.replace('\\','/')
    checks+=['file(SHA256 "${ROOT}/'+path+'" actual)','if(NOT actual STREQUAL "'+h+'")',' message(FATAL_ERROR "Source identity changed: '+path+'")','endif()']
(P/'adapter/source_identity.cmake').write_text('\n'.join(checks)+'\n',encoding='utf-8')
for arm,symbol in [('f2_default_off','make_bm_tx_experiment_index'),('f2_arena_local','make_f2_arena_local_index')]:
    p=P/'packages'/arm;p.mkdir(parents=True,exist_ok=True)
    manifest={'contract':'string-index/v1','id':arm.replace('_','-'),'source_dir':'../../adapter','cmake_target':'f2_arena_adapter','factory_header':'f2_adapter.hpp','factory_symbol':symbol,'source_identity':{'source_lock_sha256':lock_id,'arena_local':arm=='f2_arena_local','default_project_changed':False,'local_insert_edits_blocks':arm=='f2_arena_local','lookup_default':'compact' if arm=='f2_arena_local' else 'base'}}
    (p/'benchmark-adapter.json').write_text(json.dumps(manifest,indent=2)+'\n',encoding='utf-8')
print(json.dumps({'source_lock':lock_id,'files':len(lock),'packages':['f2_default_off','f2_arena_local']}))
