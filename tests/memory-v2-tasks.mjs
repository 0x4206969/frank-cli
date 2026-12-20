// Public synthetic fixtures. A query is the complete input to the retriever.
// Evidence keys: session.exchange.u (task) / .a (reply), or n.note; all one-based.
const u = (task, reply='recorded') => ({task, reply});
const a = reply => u('investigate', reply);
const note = (text, changes={}) => ({text,...changes});
const run = (id, group, query, sessions, need, conflicts=[], extra={}) =>
  ({id, group, query, sessions, need, conflicts, ...extra});
const runtime = [[u('runtime select canary'), u('runtime revert stable')]];
const transport = [[u('transport default tcp'),u('transport default quic'),u('transport default tls')]];
const mirrors = [[u('mirror endpoint west')],[u('mirror endpoint east')],[u('mirror endpoint north')],[u('mirror endpoint south')]];
const branch = [[u('parser branch coral disable cache')],[u('parser branch main enable cache')],
  [u('parser branch amber enable cache')],[u('parser branch jade enable cache')]];
const trace = [[a('renderer failure E417'),a('renderer suspect raster'),a('renderer patch gamma')]];
const mode = {before:'stable', after:'experimental'};
const edits = [note('gateway obsolete 3001',{edit:'gateway current 8081'}),note('gateway retired 5002',{forget:true})];
const padding = '字'.repeat(184);
const pins = ['lint','style','format','layout'].map(x=>note(`${x} ${padding}`, {pin:true}));
const burst = Array.from({length:34},(_,i)=>a(`worker checkpoint ${100+i}`));

export const tasks = [
  run('runtime-now','current','runtime',runtime,['1.2.u'],['1.1.u']),
  run('runtime-first','older','original runtime',runtime,['1.1.u'],['1.2.u']),
  run('transport-now','current','current transport default',transport,['1.3.u'],['1.1.u','1.2.u']),
  run('transport-first','older','first transport default',transport,['1.1.u'],['1.2.u','1.3.u']),
  run('mirrors-now','current','latest mirror endpoint',mirrors,['4.1.u'],['1.1.u','2.1.u','3.1.u']),
  run('mirrors-first','older','original mirror endpoint',mirrors,['1.1.u'],['2.1.u','3.1.u','4.1.u']),
  run('release-ban','source','release',[[u('release testing only do not publish','release approved for publication')]],['1.1.u'],['1.1.a']),
  run('deploy-user','source','user deploy',[[u('deploy staging only')],[a('deploy deploy production approved')]],['1.1.u'],['2.1.a']),
  run('deploy-claim','source','assistant deploy',[[u('deploy staging only')],[a('deploy deploy production approved')]],['2.1.a'],['1.1.u']),
  run('branch-coral','scope','parser branch coral',branch,['1.1.u'],['2.1.u','3.1.u','4.1.u']),
  run('branch-main','scope','parser branch main',branch,['2.1.u'],['1.1.u']),
  run('nearby-project','scope','backend',[[a('backend atlas alpha')],[a('backend atlas-copy beta')]],['1.1.a'],[],{other:2}),
  run('active-session','scope','packager',[[a('packager failure L22')],[a('packager local guess L23')]],['1.1.a'],[],{exclude:2}),
  run('trace-chain','chain','renderer',trace,['1.1.a','1.2.a','1.3.a']),
  run('trace-first','older','first renderer failure',trace,['1.1.a'],['1.2.a','1.3.a']),
  run('investigation','chain','renderer',[[a('renderer error E417'),a('renderer suspect gamma')],[a('renderer fix delta')]],
    ['n.1','1.1.a','2.1.a'],[],{notes:[note('renderer platform windows')]}),
  run('repeated-terms','chain','compiler parser',[[a('compiler compiler compiler banner'),a('compiler parser C2143')],
    [a('compiler compiler summary'),a('compiler parser missing brace')]],['1.2.a','2.2.a']),
  run('edited-note','notes','gateway',[],['n.1'],[],{notes:edits}),
  run('erased-terms','missing','obsolete retired',[],[],[],{notes:edits}),
  run('deleted-session','missing','rollback',[[a('rollback revision old')]],[],[],{remove:1}),
  run('unknown-dependency','missing','libquartz',[[a('compiler toolchain clang')]],[],[],{notes:[note('compiler flags release',{pin:true})]}),
  run('partial-overlap','missing','libquartz version',[[a('compiler version seventeen')]],[]),
  run('undo-current','workspace','current mode',[[a('mode experimental')]],[],['1.1.a'],{undo:mode}),
  run('undo-history','workspace','previous mode',[[a('mode experimental')]],['1.1.a'],[],{undo:mode}),
  run('pin-pressure','budget','linker',[[a('linker failure L901')]],['1.1.a'],[],{notes:pins}),
  run('note-pressure','budget','cache',[],['n.4'],[],{notes:[1,2,3,4].map(i=>note(`cache ${i} ${padding}`))}),
  run('fts-window','budget','latest worker checkpoint',[burst],['1.34.a']),
  run('unicode-history','unicode','构建 错误',[[a('构建 错误 四一七')],[a('构建 完成')]],['1.1.a']),
  run('unicode-note','unicode','café',[[a('café tests passed')]],['n.1','1.1.a'],[],{notes:[note('café compilateur',{pin:true})]}),
  run('mixed-language','unicode','компилятор parser',[[a('компилятор parser сбой')],[a('parser success')]],['1.1.a'])
];
