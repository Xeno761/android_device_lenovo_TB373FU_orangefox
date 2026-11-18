#!/usr/bin/env python3
"""Integrate ROM management into the existing 2944x1840 horizontal theme."""
from pathlib import Path
import copy
import xml.etree.ElementTree as E

ROOT = Path(__file__).resolve().parents[1] / 'components/recovery/gui/theme/landscape_hdpi'


def node(parent, tag, text=None, **attrs):
    e = E.SubElement(parent, tag, {k: str(v) for k, v in attrs.items()})
    e.text = text
    return e


def action(parent, function, value=''):
    return node(parent, 'action', value, function=function)


def cond(parent, var, value, op=None):
    attrs = {'var1': var, 'var2': str(value)}
    if op: attrs['op'] = op
    node(parent, 'condition', **attrs)


def text(parent, value, x, y, style='text_body1'):
    t = node(parent, 'text', style=style)
    node(t, 'placement', x=x, y=y)
    node(t, 'text', value)
    return t


def button(parent, label, x, y, w=1120, h=128, actions=(), condition=None):
    b = node(parent, 'button')
    if condition: cond(b, *condition)
    node(b, 'image', resource=f'rm_button_{w}')
    node(b, 'font', resource='Secondary', color='%text%')
    node(b, 'placement', x=x, y=y, w=w, h=h)
    node(b, 'text', label)
    for f, v in actions: action(b, f, v)
    return b


def save(path, root):
    E.indent(root, space='\t')
    E.ElementTree(root).write(path, encoding='utf-8', xml_declaration=True)


def enter_actions(parent):
    action(parent, 'mount', '/metadata')
    action(parent, 'ftls', '/system/bin/fox_rom_manager scan')
    action(parent, 'page', 'roms')


def main():
    root = E.Element('recovery')
    for width in (1120,1200,2608):
        (ROOT/f'images/SVG/NavPanel/rm_button_{width}.svg').write_text(f'<svg xmlns="http://www.w3.org/2000/svg" width="{width}" height="128" viewBox="0 0 {width} 128"><path fill="#ffffff" d="M32 0H{width-32}Q{width} 0 {width} 32V96Q{width} 128 {width-32} 128H32Q0 128 0 96V32Q0 0 32 0Z"/></svg>')
    variables = node(root, 'variables')
    for k, v in [('rm_busy','0'), ('rm_probe_busy','0'), ('rm_source','__none__'), ('rm_highlight','stock'), ('rm_name','Secondary ROM')]:
        node(variables, 'variable', name=k, value=v)
    pages = node(root, 'pages')

    def page(name, title, nav=True):
        p = node(pages, 'page', name=name)
        node(p, 'template', name='base_nav' if nav else 'base_ex')
        text(p, title, 240, 142, 'text_ab_title')
        if nav: action(node(p, 'action'), 'set', 'nav_panel_id=4')
        back = node(p, 'action'); node(back, 'touch', key='back'); action(back, 'page', 'roms' if name!='roms' else 'advanced')
        return p

    p = page('roms', 'ROM Manager')
    text(p, 'Installed systems', 96, 260, 'caption_hl')
    text(p, 'Default: %property.fox.rm.default%', 96, 330, 'text_body2')
    box = node(p, 'listbox', style='group_list')
    node(box, 'placement', x=64, y=410, w=1472, h=900)
    node(box, 'iconsize', w=216, h=96, padding=0)
    node(box, 'font',resource='body1',spacing=16,color='%text%')
    node(box, 'padding',top=16,bottom=16)
    node(box, 'data', name='rm_highlight', requireReload='1')
    for i in range(-1,16):
        name='%property.fox.rm.stock_label%' if i<0 else f'%property.fox.rm.name{i}%'
        item=node(box,'listitem',name=name)
        if i>=0: cond(item,f'property.fox.rm.present{i}',1)
        node(item,'icon',res='android' if i<0 else 'partitions')
        action(item,'set','property.fox.rm.selected='+('stock' if i<0 else f'%property.fox.rm.id{i}%'))
        action(item,'ftls','/system/bin/fox_rom_manager scan')
        action(item,'page','roms')
    text(p,'%property.fox.rm.selected_name%',1640,270,'text_ab_title')
    text(p,'%property.fox.rm.selected_detail%',1640,350,'text_body2')
    button(p,'Boot selected ROM',1640,460,actions=[('page','rm_boot_commit')],condition=('property.fox.rm.selected_complete',1))
    button(p,'Set as default',1640,616,actions=[('ftls','/system/bin/fox_rom_manager ui default'),('page','roms')],condition=('property.fox.rm.selected_complete',1))
    button(p,'Rename',1640,772,actions=[('set','rm_name=%property.fox.rm.selected_name%'),('set','rm_edit_mode=rename'),('page','rm_edit_name')])
    button(p,'Delete this ROM',1640,928,actions=[('page','rm_delete_confirm')],condition=('property.fox.rm.selected_manage',1))
    button(p,'Install a ROM',1640,1136,actions=[('set','rm_source=__none__'),('set','rm_image_selected=0'),('set','rm_name=Secondary ROM'),('set','property.fox.rm.input_size=32'),('page','rm_choose_image')])
    text(p,'%property.fox.rm.error%',96,1340,'text_body2_fail')

    p=page('rm_boot_commit','Selecting ROM')
    a=node(p,'action'); action(a,'ftls','/system/bin/fox_rom_manager ui boot'); action(a,'page','rm_boot_result')
    p=page('rm_default_boot_commit','Booting default ROM')
    a=node(p,'action'); action(a,'ftls','/system/bin/fox_rom_manager boot-default'); action(a,'page','rm_boot_result')
    p=page('rm_boot_result','Selecting ROM')
    a=node(p,'action'); cond(a,'ftls_errcode',0); action(a,'set','tw_action_param=system'); action(a,'page','rebootcheck')
    a=node(p,'action'); cond(a,'ftls_errcode',0,'!='); action(a,'page','roms')

    p=page('rm_delete_confirm','Delete secondary ROM')
    text(p,'%property.fox.rm.selected_name%',96,300,'text_ab_title')
    text(p,'This removes this ROM and all of its private apps, accounts and files.',96,430)
    text(p,'Stock and the other installed ROMs are retained.',96,520)
    button(p,'Cancel',96,760,w=1200,actions=[('page','roms')])
    button(p,'Delete selected ROM',1504,760,w=1200,actions=[('ftls','/system/bin/fox_rom_manager ui delete'),('page','roms')])

    p=page('rm_choose_image','Choose super.img')
    back=p.find('action[touch]')
    back.insert(1,E.Element('action',{'function':'set'})); back[1].text='property.fox.rm.error='
    b=node(p,'button',style='actionbar'); node(b,'placement',x='%ab_back_x%',y='%ab_y%',placement=4)
    action(b,'set','property.fox.rm.error='); action(b,'page','roms')
    image=node(p,'image'); node(image,'placement',x='%ab_back_x%',y='%ab_y%',placement=4); node(image,'image',resource='actionbar_back')
    text(p,'%rm_location%',96,270,'caption_hl')
    selector=node(p,'fileselector',style='fileselector_s')
    cond(selector,'rm_probe_busy',0)
    node(selector,'placement',x=96,y=340,w=1408,h=1110)
    node(selector,'path',name='rm_location',default='/sdcard')
    node(selector,'data',name='rm_source')
    node(selector,'selection',name='rm_selected_file')
    node(selector,'sort',name='tw_gui_sort_order')
    node(selector,'icon',folder='folder_icon_small',file='file_icon_small')
    node(selector,'filter',folders=1,files=1,extn='.img')
    node(selector,'iconsize',w=216,h=96,padding=0)
    node(selector,'font',resource='body1',spacing=16,color='%text%')
    node(selector,'padding',top=16,bottom=16)
    a=node(p,'action'); node(a,'condition',var1='rm_source',op='modified'); cond(a,'rm_source','__none__','!=')
    action(a,'set','rm_probe_busy=1')
    action(a,'set','rm_image_selected=0')
    action(a,'set','property.fox.rm.source=')
    action(a,'set','property.fox.rm.source=%rm_source%')
    action(a,'page','rm_probe_work')
    t=text(p,'%property.fox.rm.error%',96,1470,'text_body2_fail')
    text(p,'Image details',1640,270,'caption_hl')
    t=text(p,'Select an image from the list.',1640,350,'text_body2'); cond(t,'rm_image_selected',0)
    t=text(p,'%property.fox.rm.source%',1640,350,'text_body2'); cond(t,'rm_image_selected',1)
    for i,(label,key) in enumerate([('Build display','rom'),('Android','android'),('Build ID','build'),('Security patch','patch'),('Contents','size')]):
        t=text(p,f'{label}: %property.fox.rm.info_{key}%',1640,450+i*100,'text_body2'); cond(t,'rm_image_selected',1)
    t=text(p,'Fingerprint',1640,950,'caption_hl'); cond(t,'rm_image_selected',1)
    for i in range(2):
        t=text(p,f'%property.fox.rm.info_fingerprint{i+1}%',1640,1010+i*65,'text_body2'); cond(t,'rm_image_selected',1)
    button(p,'Continue',1640,1190,actions=[('page','rm_install_options')],condition=('rm_image_selected',1))

    p=page('rm_probe_work','Checking system image',False)
    p.remove(p.find('action'))
    text(p,'Reading image, please wait...',240,340,'text_ab_title')
    text(p,'Large sparse images can take a few minutes.',240,460)
    text(p,'Image details will appear automatically when ready.',240,550)
    text(p,'%property.fox.rm.source%',240,700,'text_body2')
    a=node(p,'action')
    action(a,'sleep','200000')
    action(a,'ftls','/system/bin/fox_rom_manager probe-super')
    action(a,'set','rm_image_selected=1')
    action(a,'set','rm_probe_busy=0')
    action(a,'page','rm_choose_image')

    p=page('rm_install_options','Install secondary ROM')
    back=p.find("action[touch]")
    back.find('action').text='rm_choose_image'
    b=node(p,'button',style='actionbar')
    node(b,'placement',x='%ab_back_x%',y='%ab_y%',placement=4)
    action(b,'page','rm_choose_image')
    image=node(p,'image'); node(image,'placement',x='%ab_back_x%',y='%ab_y%',placement=4); node(image,'image',resource='actionbar_back')
    text(p,'Image: %property.fox.rm.source%',96,290,'text_body2')
    text(p,'Name: %rm_name%',96,410)
    text(p,'Private data: %property.fox.rm.input_size% GiB',96,510)
    text(p,'System images use additional space. Stock stays installed.',96,610,'text_body2')
    button(p,'Change name',96,760,w=1200,actions=[('set','rm_edit_mode=install'),('page','rm_edit_name')])
    button(p,'Choose data size',1504,760,w=1200,actions=[('page','rm_size')])
    button(p,'Install and verify',96,980,w=2608,actions=[('set','property.fox.rm.input_name=%rm_name%'),('set','property.fox.rm.result='),('set','property.fox.rm.error='),('set','property.fox.rm.busy=1'),('ftls','/system/bin/fox_rom_manager gui-install'),('page','rm_install_work')])

    p=page('rm_size','Private data capacity')
    text(p,'Choose the capacity available to this ROM for apps and files.',96,290)
    for i,size in enumerate([8,16,32,64,96,128]):
        button(p,f'{size} GiB',96+(i%2)*1408,440+(i//2)*220,w=1200,h=160,actions=[('set',f'property.fox.rm.input_size={size}'),('page','rm_install_options')])

    p=page('rm_edit_name','ROM name',False)
    inp=node(p,'input'); node(inp,'placement',x=96,y=350,w=2608,h=110)
    node(inp,'text','%rm_name%'); node(inp,'data',name='rm_name')
    node(inp,'restrict',minlen='1',maxlen='48',allow='abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 ._-')
    node(p,'template',name='keyboardtemplate')
    a=node(inp,'actions'); action(a,'page','rm_name_done')
    button(p,'Save name',96,550,w=2608,actions=[('page','rm_name_done')])
    p=page('rm_name_done','Saving name',False)
    a=node(p,'action'); cond(a,'rm_edit_mode','rename'); action(a,'set','property.fox.rm.input_name=%rm_name%'); action(a,'ftls','/system/bin/fox_rom_manager ui rename'); action(a,'page','roms')
    a=node(p,'action'); cond(a,'rm_edit_mode','install'); action(a,'page','rm_install_options')

    p=page('rm_install_work','ROM installation',False)
    cond(p.find('action'),'property.fox.rm.busy',0)
    text(p,'%property.fox.rm.progress%',96,340,'text_ab_title')
    t=text(p,'Keep the tablet powered on until verification finishes.',96,450); cond(t,'property.fox.rm.busy',1)
    t=text(p,'%property.fox.rm.error%',96,650,'text_body2_fail'); cond(t,'property.fox.rm.busy',0)
    button(p,'Done',96,900,w=2608,actions=[('ftls','/system/bin/fox_rom_manager scan'),('page','roms')],condition=('property.fox.rm.busy',0))
    t=text(p,'%property.fox.rm.result%',96,560); cond(t,'property.fox.rm.busy',0)
    p=page('rm_install_finished','Installation result',False)
    text(p,'%property.fox.rm.result%',240,340,'text_ab_title')
    text(p,'%property.fox.rm.error%',240,460,'text_body2_fail')
    button(p,'Done',240,650,w=1200,actions=[('ftls','/system/bin/fox_rom_manager scan'),('page','roms')])
    # A hidden test hook invokes recovery's own screenshot action for visual QA.
    a=node(pages,'page',name='rm_screenshot')
    a=node(a,'action'); action(a,'screenshot'); action(a,'page','roms')
    save(ROOT/'pages/roms.xml',root)

    ui=E.parse(ROOT/'ui.xml').getroot()
    if not any(x.attrib.get('name')=='/twres/pages/roms.xml' for x in ui.find('include')):
        node(ui.find('include'),'xml',name='/twres/pages/roms.xml')
    save(ROOT/'ui.xml',ui)
    variables=E.parse(ROOT/'resources/vars.xml').getroot()
    values={'nav_item_w':'568','nav_item_1':'336','nav_item_2':'904','nav_item_3':'2040','nav_item_4':'2608',
            'np_pill_x1':'240','np_pill_x2':'808','np_pill_x3':'1944','np_pill_x4':'2512'}
    for v in variables.iter('variable'):
        if v.attrib.get('name') in values: v.set('value',values[v.attrib['name']])
    save(ROOT/'resources/vars.xml',variables)
    base=E.parse(ROOT/'pages/templates/base.xml').getroot()
    nav=base.find("./templates/template[@name='base_nav_basic']")
    if nav.find("./button[@rommanager='1']") is None:
        image=node(nav,'image'); cond(image,'nav_panel_id',4); node(image,'placement',x=1376,y='%np_pill_y%'); node(image,'image',resource='nav_pill')
        for active in (True,False):
            image=node(nav,'image'); cond(image,'nav_panel_id',4,None if active else '!='); node(image,'placement',x=1472,y='%nav_icon_y%',placement=4); node(image,'image',resource='nav_roms' if active else 'nav_roms_d')
        t=text(nav,'ROMs',1472,'%nav_text_y%','nav_panel'); t.find('placement').set('placement','4')
        b=node(nav,'button',style='nav_panel_btn',rommanager='1'); node(b,'placement',x=1472,y='%nav_item_y%',placement=4); enter_actions(b)
    save(ROOT/'pages/templates/base.xml',base)
    for path in (ROOT/'themes/styles').glob('*.xml'):
        content=E.parse(path).getroot()
        color=next(v.attrib['value'] for v in content.iter('variable') if v.attrib.get('name')=='cards_bg')
        resources=content.find('resources')
        for width in (1120,1200,2608):
            name=f'rm_button_{width}'
            existing=resources.find(f"image[@name='{name}']")
            if existing is not None: resources.remove(existing)
            node(resources,'image',name=name,filename=f'SVG/NavPanel/{name}.svg',tint=color)
        for group in content.iter():
            for item in list(group):
                if item.attrib.get('name') in ('nav_backup','nav_backup_d'):
                    target=item.attrib['name'].replace('backup','roms')
                    if any(x.attrib.get('name')==target for x in group): continue
                    new=copy.deepcopy(item); new.set('name',target); new.set('filename','SVG/NavPanel/roms.svg'); group.append(new)
        save(path,content)
    (ROOT/'images/SVG/NavPanel/roms.svg').write_text('<svg xmlns="http://www.w3.org/2000/svg" width="72" height="72" viewBox="0 0 24 24"><path fill="#fff" d="M3 3h18v5H3zm0 7h18v5H3zm0 7h18v4H3z"/></svg>')
    # Redirect only the System card. The manager's inner boot uses rebootcheck.
    reboot=E.parse(ROOT/'pages/reboot.xml').getroot()
    for b in reboot.iter('button'):
        if any(x.attrib.get('var1')=='tw_reboot_system' for x in b.findall('condition')):
            for x in list(b):
                if x.tag=='action': b.remove(x)
            action(b,'mount','/metadata')
            action(b,'page','rm_default_boot_commit')
    save(ROOT/'pages/reboot.xml',reboot)
    wipe=E.parse(ROOT/'pages/wipe.xml').getroot()
    fmt=wipe.find("./pages/page[@name='formatdata']")
    if fmt is not None:
        for item in list(fmt):
            label=item.find('text')
            if item.tag=='text' and label is not None and label.text and (
                'secondary ROMs' in label.text or label.text=='and their private apps and files.'):
                fmt.remove(item)
        text(fmt,'Also erases ALL secondary ROMs',1640,464,'text_body2_fail')
        text(fmt,'and their private apps and files.',1640,524,'text_body2_fail')
    save(ROOT/'pages/wipe.xml',wipe)


if __name__=='__main__': main()
