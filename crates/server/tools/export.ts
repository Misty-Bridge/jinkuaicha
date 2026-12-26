// Node 24. Only copy reviewed paths. Never read local configuration or follow links.
import { createHash } from 'node:crypto'
import { dirname, resolve, relative, sep, isAbsolute } from 'node:path'
import { existsSync, lstatSync, mkdirSync, readFileSync, writeFileSync, realpathSync } from 'node:fs'

const root = realpathSync(resolve(import.meta.dirname, '../../..'))
const arg = process.argv[2]
if (!arg || process.argv.length !== 3) throw Error('Usage: node crates/server/tools/export.ts NEW_DIRECTORY')
const out = resolve(arg)
const parent = realpathSync(dirname(out))
const within = relative(root, parent)
if (existsSync(out) || !(isAbsolute(within) || within === '..' || within.startsWith('..' + sep)))
  throw Error('Destination must be a new directory outside the source tree')
const manifest = 'crates/server/tools/files.txt'
const files = readFileSync(resolve(root, manifest), 'utf8').trim().split(/\r?\n/)
const pending = new Map<string, Buffer>()
const decoder = new TextDecoder('utf-8', {fatal:true})
for (const file of files) {
  if (file !== "web/functions/api/[[path]].ts" && !/^(?:Cargo\.(?:toml|lock)|LICENSE|(?:crates\/(?:server|market|identity|ingest|formula|operations)|contracts|web|qa|ops)\/[A-Za-z0-9_./-]+)$/.test(file))
    throw Error('Invalid path in manifest')
  let src = root
  for (const part of file.split('/')) {
    if (!part || part === '..' || part === '.' || (part.startsWith('.') && part !== '.gitignore') ||
        /^(node_modules|target|dist|coverage|cache|test-results)$/i.test(part)) throw Error('Disallowed path')
    src = resolve(src, part)
    if (lstatSync(src).isSymbolicLink()) throw Error('Link rejected ' + file)
  }
  const info = lstatSync(src)
  if (!info.isFile() || info.size > 4_194_304 || info.nlink !== 1) throw Error('Unsafe file ' + file)
  let bytes = readFileSync(src)
  if (['web/public/brand.png','web/public/brand-512.png'].includes(file)) {
    if (bytes.subarray(0,8).toString('hex') !== '89504e470d0a1a0a') throw Error('Invalid brand asset')
  } else {
    let body: string
    try {
      body = decoder.decode(bytes)
    } catch {
      console.error('Invalid UTF-8: ' + file)
      process.exit(1)
    }
    if (/\x00|(?:[A-Z]:[\\/]+Users[\\/]|(?<![\w./-])\/(?:Users|home)\/[^/\r\n]+\/)|-----BEGIN (?:\w+ )?PRIVATE KEY-----|(?:github_pat_|gh[pousr]_)[A-Za-z0-9_]{25,}|(?:postgres(?:ql)?|https?):\/\/[^\s/@:]+:[^\s/@]+@|AKIA[A-Z0-9]{16}|LTAI[A-Za-z0-9]{16,}/i.test(body))
      throw Error('Review content ' + file)
    const lf = body.replace(/\r\n?/g, '\n').replace(/^[ \t]+$/gm, '').replace(/[ \t\n]+$/u, '')
    if (/[ \t]+\n/.test(lf)) throw Error('Review trailing spaces ' + file)
    bytes = Buffer.from(lf ? lf + '\n' : '')
  }
  if (pending.has(file)) throw Error('Duplicate ' + file)
  pending.set(file, bytes)
}
for (const dir of ['web','qa','crates/identity/cloud']) {
  const pkg = JSON.parse(pending.get(dir+'/package.json')!.toString())
  const lock = JSON.parse(pending.get(dir+'/package-lock.json')!.toString())
  for (const kind of ['dependencies','devDependencies']) {
    const fields = (obj:Record<string,string>) => JSON.stringify(Object.entries(obj ?? {}).sort())
    if (fields(pkg[kind]) !== fields(lock.packages[''][kind])) throw Error('Stale npm lock '+dir)
  }
  for (const [name, meta] of Object.entries<any>(lock.packages)) {
    if (name && (!meta.resolved?.startsWith('https://registry.npmjs.org/') || !meta.integrity))
      throw Error('Incomplete npm lock '+dir)
  }
}
pending.set('.github/workflows/verify.yml', pending.get('crates/server/tools/verify.yml')!)
pending.set('.gitattributes', Buffer.from('* text=auto eol=lf\n*.png binary\n'))
pending.set('README.md', pending.get('crates/server/tools/README.md')!)
pending.set('.gitignore', Buffer.from('/target/\nnode_modules/\ndist/\n.env*\n*.log\n*.pem\n*.key\n*.pfx\n*.dump\ncoverage/\ntest-results/\nplaywright-report/\n.bench/\n*.tsbuildinfo\n'))
mkdirSync(out)
const digest = createHash('sha256')
for (const [name, bytes] of [...pending.entries()].sort(([a],[b]) => a < b ? -1 : 1)) {
  const dest = resolve(out,name)
  mkdirSync(dirname(dest), { recursive:true })
  writeFileSync(dest,bytes,{flag:'wx'})
  digest.update(name+'\0').update(createHash('sha256').update(bytes).digest())
}
console.log(pending.size, 'files, tree SHA256', digest.digest('hex'))
