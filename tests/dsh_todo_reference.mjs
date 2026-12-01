// Execute unchanged, pinned upstream normalization + execute method bodies.
// Boundary peers supply only an owning session append sink. Registry schema,
// Cordis lifecycle, durable persistence and whole-tool parity are separate gates.
import fs from 'node:fs';import crypto from 'node:crypto';import vm from 'node:vm';import {stripTypeScriptTypes} from 'node:module';
const [source,expectedSHA]=process.argv.slice(2);const raw=fs.readFileSync(source,'utf8');
if(crypto.createHash('sha256').update(raw).digest('hex')!==expectedSHA)throw Error('Pinned upstream source hash mismatch');
const normalize=raw.match(/^function toTodoList\([\s\S]*?^\}/m)?.[0];const execute=raw.match(/^    execute\(args, exec\) \{[\s\S]*?^    \},/m)?.[0];if(!normalize||!execute)throw Error('Reviewed upstream function boundaries changed');
const compiled=stripTypeScriptTypes(normalize+'\nconst implementation = ({'+execute+'}).execute;', {mode:'strip'});
const cases=fs.readFileSync(0,'utf8').trim().split('\n').map(s=>JSON.parse(s));
for(const row of cases){const events=[];const context=vm.createContext({allowParallel:row.parallel,input:row.input,exec:{agent:{session:{append:(name,value)=>events.push({name,value})}}}});vm.runInContext(compiled,context);let result;try{result={id:row.id,accepted:true,value:await vm.runInContext('implementation(input,exec)',context)}}catch{result={id:row.id,accepted:false}}process.stdout.write(JSON.stringify(result)+'\n');}
