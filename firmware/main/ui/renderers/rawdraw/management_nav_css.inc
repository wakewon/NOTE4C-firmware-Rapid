R"CSS(
.manage-header{display:grid;grid-template-columns:minmax(0,1fr) auto;align-items:center;gap:4px 12px;margin:0 0 16px;padding:0 0 14px;border:0;border-bottom:2px solid currentColor}
.manage-header h1{grid-column:1;margin:0;padding:0;border:0;font:600 clamp(26px,5vw,36px)/1.2 "Songti SC","Noto Serif CJK SC",serif}
.manage-header .manage-home{grid-column:1/-1;justify-self:start;display:inline-flex;align-items:center;gap:8px;min-height:44px;color:inherit;text-decoration:none;font:600 14px/1.2 system-ui,sans-serif}
.manage-home::before{content:"";width:7px;height:7px;border-left:2px solid currentColor;border-bottom:2px solid currentColor;transform:rotate(45deg)}
.manage-home:hover{color:#842c24;text-decoration:underline;text-underline-offset:4px}.manage-home:focus-visible{outline:2px solid #842c24;outline-offset:2px}
.actions,.action-row{display:flex;flex-wrap:wrap;align-items:center;justify-content:flex-start;gap:8px 10px}
form .actions,.action-row{margin-block:14px 0}.actions>button,.action-row>button{min-height:42px;max-width:100%;line-height:1.35}
.form-note{display:block;margin-top:10px;overflow-wrap:anywhere}.saved-note{display:inline-flex;align-items:baseline;gap:.55em;padding:5px 10px;border-left:3px solid #447052;background:#e9f0e5;color:#294735;font-size:14px;font-weight:600}.saved-note::before{content:"✓"}
)CSS"
