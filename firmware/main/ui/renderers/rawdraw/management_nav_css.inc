R"CSS(
.manage-header{display:grid;grid-template-columns:minmax(0,1fr) auto;align-items:center;gap:4px 12px;margin:0 0 16px;padding:0 0 14px;border:0;border-bottom:2px solid currentColor}
.manage-header h1{grid-column:1;margin:0;padding:0;border:0;font:600 clamp(26px,5vw,36px)/1.2 "Songti SC","Noto Serif CJK SC",serif}
.manage-header .manage-home{grid-column:1/-1;justify-self:start;display:inline-flex;align-items:center;gap:8px;min-height:44px;color:inherit;text-decoration:none;font:600 14px/1.2 system-ui,sans-serif}
.manage-home::before{content:"";width:7px;height:7px;border-left:2px solid currentColor;border-bottom:2px solid currentColor;transform:rotate(45deg)}
.manage-home:hover{color:#842c24;text-decoration:underline;text-underline-offset:4px}.manage-home:focus-visible{outline:2px solid #842c24;outline-offset:2px}
.actions,.action-row{display:flex;flex-wrap:wrap;align-items:center;justify-content:flex-start;gap:8px 10px}
form .actions,.action-row{margin-block:14px 0}.actions>button,.action-row>button{min-height:42px;max-width:100%;line-height:1.35}
.form-note{display:block;margin-top:10px;overflow-wrap:anywhere}.saved-note{display:inline-flex;align-items:baseline;gap:.55em;padding:5px 10px;border-left:3px solid #447052;background:#e9f0e5;color:#294735;font-size:14px;font-weight:600}.saved-note::before{content:"✓"}

:root{--ink:#24251f;--accent:#9e3328;--paper:#f6f4ed}
body{background:var(--paper);color:var(--ink)}
main{max-width:1020px;margin:auto;padding:26px clamp(16px,4vw,40px) 48px}
.tabs{display:flex;gap:4px;border-bottom:1px solid #aaa799;padding:0 0 8px;flex-wrap:wrap}.tabs a{padding:8px 16px;text-decoration:none;border-radius:3px;font-weight:650}.tabs a[aria-current]{background:var(--ink);color:white}
.tabs a{display:inline-flex;align-items:center;min-height:42px;color:inherit}
.tabs a:hover:not([aria-current]){background:#eae6db}
.manage-card{margin:10px 0 18px;padding:18px;background:#fffdf8;border:1px solid #d2cabd;border-top:4px solid #ab3027;border-radius:0}
.manage-card h2,.manage-card h3{margin:0;font:600 20px/1.3 "Songti SC","Noto Serif CJK SC",serif}
.manage-card h3{font-size:17px}.manage-card select,.manage-card input:not([type=checkbox]){min-height:42px;border-color:#a99f90;border-radius:3px}
.manage-card select{appearance:none;-webkit-appearance:none;padding-right:32px;background-color:#fff;background-image:linear-gradient(45deg,transparent 50%,#655c51 50%),linear-gradient(135deg,#655c51 50%,transparent 50%);background-position:right 16px center,right 11px center;background-size:5px 5px;background-repeat:no-repeat}
.manage-card button.primary{background:#9d2923;border-color:#9d2923;color:white}
@media(max-width:680px){main{padding:12px 14px 32px}.tabs a{padding:8px 12px}}
)CSS"
