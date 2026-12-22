"""Renders the cut of resolve.py to one small mp4 with the music and the captions drawn where the titles stand.

    python preview.py <work folder> <first beat> <last beat> <out.mp4> [height] [crf] [photo]      # and <out>_9x16.mp4, the centre crop

photo renders the second timeline. A shot that is not filmed yet, or is too short, shows as a grey slate with its name.
"""
import os,subprocess,sys
from concurrent.futures import ThreadPoolExecutor
from PIL import Image,ImageDraw,ImageFont
import resolve as R
photo="photo" in sys.argv; sys.argv=[a for a in sys.argv if a!="photo"]; EDIT,CAPS,BAR=(R.PHOTO,R.PHOTO_CAPTIONS,R.PHOTO_MUSIC_BAR) if photo else (R.EDIT,R.CAPTIONS,0)
work,b0,b1,out=sys.argv[1],float(sys.argv[2]),float(sys.argv[3]),sys.argv[4]; H=int(sys.argv[5]) if len(sys.argv)>5 else 540; crf=sys.argv[6] if len(sys.argv)>6 else "29"; W=H*16//9
os.makedirs(work,exist_ok=True); run=lambda a:subprocess.run(["ffmpeg","-v","error","-y",*a],check=True)
J=[]; at=0.
for i,s in enumerate(EDIT):
    if b0<=at<b1:
        d="draft" in s; J.append((os.path.join(R.DRAFT_DIR,f"draft_{s['draft']}.mp4") if d else R.path_of(s["clip"]),s["start"]/60 if d else s["ss"],1 if d else s["speed"],round(s["beats"]*R.BEAT)+(R.LEAD if i==0 else 0),f"{work}/{i:02}.mp4"))
    at+=s["beats"]
def cut(j):
    p,ss,v,n,o=j
    if not os.path.exists(p) or ("draft_" in p and R.frames_of(p)<ss*60+n):
        im=Image.new("RGB",(W,H),(40,40,40)); ImageDraw.Draw(im).text((W/2,H/2),"NOT FILMED\n"+os.path.basename(p)[6:-4],font=ImageFont.truetype("C:/Windows/Fonts/segoeui.ttf",H//18),fill="white",anchor="mm",align="center"); im.save(o+".png"); print("slate",p)
        return run(["-loop","1","-framerate","60","-i",o+".png","-vf","format=yuv420p","-frames:v",str(n),"-c:v","libx264","-preset","ultrafast",o])
    run(["-ss",f"{ss:.4f}","-i",p,"-vf",f"setpts=(PTS-STARTPTS)/{v},fps=60,scale={W}:{H}:force_original_aspect_ratio=increase,crop={W}:{H},format=yuv420p","-an","-frames:v",str(n),"-c:v","libx264","-preset","ultrafast","-crf","14",o])
with ThreadPoolExecutor(4) as t: list(t.map(cut,J))
open(work+"/list.txt","w").write("".join(f"file '{os.path.abspath(j[4])}'\n" for j in J).replace("\\","/"))
inp,flt,last=[],[],"0:v"; k=2; zero=(R.LEAD if b0 else 0)/60+b0*R.BEAT/60
for lane,a,b,text,*look in CAPS:
    if not b0<=a<b1: continue
    f=ImageFont.truetype("C:/Windows/Fonts/"+("seguisb.ttf" if {"bold","black"}&set(look) else "segoeuil.ttf"),(96 if text=="2040" else 42) if lane==1 else 64); im=Image.new("RGBA",(1920,1080)); y=540-1080*(-42 if "low" in look else -30 if lane==1 else 38)/100
    ImageDraw.Draw(im).multiline_text((960,y),text,font=f,fill="black" if "black" in look else "white",anchor="mm",align="center",spacing=12); im.resize((W,H),Image.LANCZOS).save(f"{work}/t{k}.png")
    t0,t1=((R.LEAD+x*R.BEAT)/60-zero for x in (a,b)); inp+=["-i",f"{work}/t{k}.png"]; flt.append(f"[{last}][{k}:v]overlay=enable='between(t,{t0:.3f},{t1-.001:.3f})'[v{k}]"); last=f"v{k}"; k+=1
cw=round(H*9/16/2)*2; flt.append(f"[{last}]split[a][b];[b]crop={cw}:{H}[c]")
enc=["-c:v","libx264","-preset","medium","-crf",crf,"-pix_fmt","yuv420p","-c:a","aac","-b:a","160k","-shortest"]
run(["-f","concat","-safe","0","-i",work+"/list.txt","-ss",f"{zero+BAR*160/60:.4f}","-i",R.MUSIC,*inp,"-filter_complex",";".join(flt),"-map","[a]","-map","1:a",*enc,out,"-map","[c]","-map","1:a",*enc,out.replace(".mp4","_9x16.mp4")])
