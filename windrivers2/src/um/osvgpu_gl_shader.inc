// Translate the supported GLSL surface language into the HLSL accepted by
// the same system D3D compiler used to build the fixed-function shaders.
struct GLSLCompiler {
    ShaderModule &module;
    bool vertex;
    bool points=false,legacy_color=false;
    int language=330;
    std::vector<std::string> tokens;
    size_t pos = 0;
    std::map<std::string,std::string> types;
    std::string declarations, functions;
    std::string error;
    explicit GLSLCompiler(ShaderModule &out, bool vs) : module(out), vertex(vs) {}

    static bool ident(char c) { return isalpha(static_cast<unsigned char>(c)) || c=='_'; }
    static bool digit(char c) { return isdigit(static_cast<unsigned char>(c)) != 0; }
    bool fail(const std::string &reason) {
        if (error.empty()) error = reason + " near token " + std::to_string(pos) + " (" + peek() + ")";
        return false;
    }
    const std::string &peek(size_t ahead=0) const {
        static const std::string eof="<end>";
        return pos+ahead<tokens.size()?tokens[pos+ahead]:eof;
    }
    bool eat(const char *s) { if (peek()!=s) return false; ++pos; return true; }
    bool need(const char *s) { return eat(s) || fail(std::string("expected ")+s); }
    bool name(std::string &out) {
        if (!ident(peek()[0])) return fail("expected identifier");
        out=tokens[pos++]; return true;
    }
    bool lex(const std::string &src) {
        if (src.size()>1024*1024) return fail("shader exceeds source limit");
        for (size_t i=0;i<src.size();) {
            char c=src[i];
            if (isspace(static_cast<unsigned char>(c))) { ++i; continue; }
            if (src.compare(i,2,"//")==0) { i=src.find('\n',i); if(i==src.npos) break; continue; }
            if (src.compare(i,2,"/*")==0) { i=src.find("*/",i+2); if(i==src.npos) return fail("unterminated comment"); i+=2; continue; }
            size_t start=i++;
            if (ident(c)) while (i<src.size() && (ident(src[i])||digit(src[i]))) ++i;
            else if (digit(c) || (c=='.' && i<src.size() && digit(src[i]))) {
                if(c=='0' && i<src.size() && (src[i]=='x'||src[i]=='X')) {
                    ++i; while(i<src.size() && isxdigit(static_cast<unsigned char>(src[i]))) ++i;
                }
                while(i<src.size() && (digit(src[i])||src[i]=='.')) ++i;
                if(i<src.size() && (src[i]=='e'||src[i]=='E')) {
                    ++i; if(i<src.size() && (src[i]=='+'||src[i]=='-')) ++i;
                    while(i<src.size() && digit(src[i])) ++i;
                }
                if(i<src.size() && (src[i]=='f'||src[i]=='u')) ++i;
            } else if (i<src.size()) {
                auto pair=src.substr(start,2);
                for(auto op:{"++","--","+=","-=","*=","/=","!=","==","<=",">=","&&","||","<<",">>","&=","|=","^=","%="})
                    if(pair==op) { ++i; break; }
            }
            tokens.push_back(src.substr(start,i-start));
        }
        return true;
    }
    static std::string htype(const std::string &t) {
        if(t=="uint"||t=="float"||t=="int"||t=="bool"||t=="void") return t;
        if((t.rfind("ivec",0)==0||t.rfind("uvec",0)==0) && t.size()==5 && t.back()>='2' && t.back()<='4') return (t[0]=='i'?"int":"uint")+t.substr(4);
        if(t=="vec2"||t=="vec3"||t=="vec4") return "float"+t.substr(3);
        if(t=="mat2"||t=="mat3"||t=="mat4") return "float"+t.substr(3)+"x"+t.substr(3);
        return {};
    }
    static bool sampler(const std::string &t) { return t=="sampler2D" || t=="samplerCube" || t=="sampler2DArray" || t=="usampler2D" || t=="isampler2D"; }
    struct Field { std::string type,name; unsigned count,offset; };
    std::map<std::string,std::vector<Field>> structures;
    std::map<std::string,unsigned> sizes, arrays;
    std::map<std::string,std::string> uniform_targets;
    std::map<std::string,std::map<std::string,std::string>> instances;
    bool add_struct_uniform(const std::string &type,const std::string &name,const std::string &target,unsigned count) {
        if(count) {
            for(unsigned i=0;i<count;++i) {
                auto index="["+std::to_string(i)+"]";
                if(!add_struct_uniform(type,name+index,target+index,0))return false;
            }
        } else if(structures.count(type)) {
            for(auto &f:structures.at(type))
                if(!add_struct_uniform(f.type,name+"."+f.name,target+".m_"+f.name,f.count))return false;
        } else {
            if(module.uniforms.size()>=16)return fail("uniform slot limit");
            uniform_targets[name]=target;
            module.uniforms.push_back({type,name,int(module.uniforms.size()),false});
        }
        return true;
    }
    std::string type_name(const std::string &t) const {
        return structures.count(t)?"S_"+t:htype(t);
    }
    unsigned bytes(const std::string &t) const {
        if(sizes.count(t)) return sizes.at(t);
        if(t=="mat4") return 64;
        if(t=="mat3") return 48;
        if(t=="mat2") return 32;
        return t.find("vec")!=t.npos?4*(t.back()-'0'):4;
    }
    bool dimension(unsigned &n) {
        n=0;
        if(!eat("[")) return true;
        auto raw=peek();
        if(raw.size()>4 || raw.find_first_not_of("0123456789")!=raw.npos ||
           !(n=unsigned(atoi(raw.c_str()))) || n>1024) return fail("expected array size 1..1024");
        ++pos;
        return need("]");
    }
    unsigned field_offset(unsigned end,const std::string &type,unsigned count) const {
        unsigned align=count || structures.count(type)?16:std::min(bytes(type)==12?16u:bytes(type),16u);
        return (end+align-1)&~(align-1);
    }
    unsigned span(const std::string &type,unsigned count) const {
        return count?((bytes(type)+15)&~15u)*count:bytes(type);
    }
    void reflect(const std::string &block,const std::string &name,const std::string &type,
                 unsigned offset,unsigned count) {
        if(!structures.count(type)) {
            module.members.push_back({block,name+(count?"[0]":""),type,offset,count?count:1,
                                      count?span(type,1):0});
            return;
        }
        for(unsigned i=0;i<std::max(1u,count);++i)
            for(auto &f:structures.at(type))
                reflect(block,name+(count?"["+std::to_string(i)+"]":"")+"."+f.name,
                        f.type,offset+i*bytes(type)+f.offset,f.count);
    }
    struct Expr { std::string text,type; };
    static int precedence(const std::string &op) {
        if(op=="="||op=="+="||op=="-="||op=="*="||op=="/="||op=="%="||op=="&="||op=="|="||op=="^=") return 1;
        static const std::vector<std::vector<std::string>> levels={
            {"||"},{"&&"},{"|"},{"^"},{"&"},{"==","!="},{"<",">","<=",">="},{"<<",">>"},{"+","-"},{"*","/","%"}};
        for(size_t i=0;i<levels.size();++i)
            if(std::find(levels[i].begin(),levels[i].end(),op)!=levels[i].end()) return int(i)+2;
        return 0;
    }
    unsigned nest=0;
    Expr expr(int min=1) {
        struct Depth { unsigned &n; ~Depth(){--n;} } guard{nest};
        if(++nest>64) { fail("expression nesting limit"); return {}; }
        Expr v;
        if(eat("(")) { v=expr(); need(")"); }
        else if(peek()=="-"||peek()=="!"||peek()=="+"||peek()=="~") {
            auto op=tokens[pos++]; v=expr(12); v.text="("+op+v.text+")";
        } else if(digit(peek()[0])||peek()[0]=='.') { auto literal=tokens[pos++]; v={literal,literal.back()=='u'?"uint":literal.find_first_of(".eEf")!=literal.npos?"float":"int"}; }
        else {
            std::string n;
            if(!name(n)) return {};
            if(eat("(")) {
                std::vector<Expr> args;
                if(!eat(")")) {
                    do { args.push_back(expr()); } while(error.empty() && eat(","));
                    if(!need(")")) return {};
                }
                if(n=="texture2D" || n=="textureCube") n="texture";
                bool sample=n=="texture"||n=="textureLod";
                if(n=="textureSize" || n=="texelFetch") {
                    if(args.size()!=(n=="textureSize"?2u:3u) || !sampler(args[0].type)) {fail("invalid texture lookup");return {};}
                    if(n=="textureSize") v={"size_"+args[0].text+"("+args[1].text+")",args[0].type=="sampler2DArray"?"ivec3":"ivec2"};
                    else if(args[0].type=="sampler2DArray") v={args[0].text+".Load(int4("+args[1].text+","+args[2].text+"))","vec4"};
                    else if(args[0].type!="samplerCube") v={args[0].text+".Load(int3("+args[1].text+","+args[2].text+"))",args[0].type=="usampler2D"?"uvec4":args[0].type=="isampler2D"?"ivec4":"vec4"};
                    else {fail("texelFetch requires sampler2D");return {};}
                } else if(sample) {
                    if(args.size()!=(n=="texture"?2u:3u)||!sampler(args[0].type)) { fail("invalid texture arguments"); return {}; }
                    auto tex=args[0].text;
                    auto coord=args[1].text;
                    if(args[0].type=="samplerCube")
                        coord="cube_coord_"+tex+"("+coord+","+(args.size()==3?args[2].text:"0")+")";
                    v={tex+(n=="texture"?".Sample(":".SampleLevel(")+tex+"_state,"+coord+
                       (args.size()==3?","+args[2].text:"")+")","vec4"};
                } else {
                    auto fn=htype(n);
                    std::string type=n;
                    if(structures.count(n))fn="construct_"+n;
                    if(fn.empty()) {
                        bool builtin=false;
                        for(auto b:{"dot","cross","normalize","length","mix","clamp","min","max","pow","sin","cos","reflect"})
                            if(n==b) builtin=true;
                        if(!builtin && !types.count(n)) { fail("unsupported function "+n); return {}; }
                        fn=builtin?(n=="mix"?"lerp":n):"g_"+n;
                        type=!builtin?types[n]:(n=="dot"||n=="length"?"float":args.empty()?"":args[0].type);
                    }
                    std::string list;
                    for(auto &a:args) { if(!list.empty()) list+=","; list+=a.text; }
                    if(n.rfind("mat",0)==0) {
                        if(args.size()==1 && (args[0].type=="float" || args[0].type=="int")) {
                            int dim=n[3]-'0';
                            std::string diagonal;
                            for(int row=0;row<dim;++row) for(int col=0;col<dim;++col) {
                                if(!diagonal.empty()) diagonal+=",";
                                diagonal+=row==col?list:"0.0";
                            }
                            v={fn+"("+diagonal+")",type};
                        } else if(args.size()==1) v={"(("+fn+")("+list+"))",type};
                        else v={"transpose("+fn+"("+list+"))",type};
                    } else if(n.find("vec")!=n.npos && args.size()==1) v={"(("+fn+")("+list+"))",type};
                    else v={fn+"("+list+")",type};
                }
            } else {
                if(n=="true"||n=="false") v={n,"bool"};
                else if(instances.count(n)) {
                    std::string field;
                    if(!need(".")||!name(field)||!instances[n].count(field)){fail("unknown block member");return {};}
                    auto symbol=instances[n][field];v={"g_"+symbol,types[symbol]};
                }
                else if(types.count(n)) v={"g_"+n,types[n]};
                else { fail("unknown identifier "+n); return {}; }
            }
        }
        while(error.empty()) {
            if(eat("[")) {
                if(sampler(v.type)) {
                    auto index=peek(),name=v.text.substr(2);
                    if(index.size()>4||index.find_first_not_of("0123456789")!=index.npos||
                       !arrays.count(name)||unsigned(atoi(index.c_str()))>=arrays.at(name)) {
                        fail("sampler array requires an in-range constant index");return {};
                    }
                    ++pos; v.text+="_element"+index;
                } else { auto index=expr(); v.text+="["+index.text+"]"; }
                if(!need("]")) return {};
                continue;
            }
            if(eat(".")) {
                std::string sw;
                if(!name(sw)) return {};
                if(structures.count(v.type)) {
                    auto &fields=structures.at(v.type);
                    auto f=std::find_if(fields.begin(),fields.end(),[&](auto &x){return x.name==sw;});
                    if(f==fields.end()){fail("unknown struct field "+sw);return {};}
                    v.text+=".m_"+sw;v.type=f->type;continue;
                }
                if(sw.size()>4) { fail("invalid swizzle"); return {}; }
                v.text+="."+sw; v.type=sw.size()==1?"float":"vec"+std::to_string(sw.size()); continue;
            }
            if(eat("++")) { v.text+="++"; continue; }
            if(eat("--")) { v.text+="--"; continue; }
            auto op=peek(); int prec=precedence(op);
            if(prec<min) break;
            if(language<130 && op.find_first_of("&|^%<>")!=op.npos &&
               op!="&&" && op!="||" && op!="<" && op!=">" && op!="<=" && op!=">=") {
                fail("integer operator requires GLSL 1.30");return {};
            }
            ++pos; auto r=expr(prec+(prec==1?0:1));
            bool lm=v.type.rfind("mat",0)==0, rm=r.type.rfind("mat",0)==0;
            if(op=="*" && (lm||rm) && v.type!="float" && r.type!="float") {
                v.text="mul("+v.text+","+r.text+")";
                if(lm && !rm) v.type=r.type;
            } else {
                v.text="("+v.text+op+r.text+")";
                if(v.type=="float" && prec>1) v.type=r.type;
            }
        }
        return v;
    }
    unsigned statement_depth=0;
    bool statement(std::string &out) {
        struct Depth { unsigned &n; ~Depth(){--n;} } guard{statement_depth};
        if(++statement_depth>64) return fail("statement nesting limit");
        if(eat("{")) {
            out+="{"; while(!eat("}")) if(!statement(out)) return false;
            out+="}"; return true;
        }
        if(eat("if")) {
            if(!need("(")) return false;
            out+="if("+expr().text+")";
            if(!need(")")||!statement(out)) return false;
            if(eat("else")) { out+=" else "; return statement(out); }
            return true;
        }
        if(eat("for")) {
            std::string i;
            if(!need("(")||!need("int")||!name(i)||!need("=")||!need("0")||!need(";")||
               !need(i.c_str())||!need("<")) return fail("expected bounded integer for loop");
            auto limit=peek();
            bool uniform_bound=std::any_of(module.uniforms.begin(),module.uniforms.end(),[&](auto &u){return u.name==limit && u.type=="int";});
            if(uniform_bound) {limit="min(g_"+limit+",1024)";module.log+="Uniform loop capped at 1024 iterations.\n";}
            else if(limit.size()>3 || limit.find_first_not_of("0123456789")!=limit.npos)
                return fail("expected constant or int uniform loop bound");
            ++pos;
            if(!need(";")) return false;
            if(eat("++")) { if(!need(i.c_str())) return false; }
            else if(!need(i.c_str())||!need("++")) return false;
            if(!need(")")) return false;
            types[i]="int";
            out+="[loop] for(int g_"+i+"=0, guard=0;g_"+i+"<"+limit+" && guard<"+limit+";++g_"+i+",++guard)";
            return statement(out);
        }
        if(eat("discard")) {
            if(vertex) return fail("discard requires fragment stage");
            out+="discard;";return need(";");
        }
        bool constant=eat("const");
        if(constant)out+="const ";
        if(eat("return")) { out+="return "; if(peek()!=";") out+=expr().text; }
        else if(!type_name(peek()).empty()) {
            auto type=tokens[pos++]; std::string n;
            if(!name(n)) return false;
            types[n]=type; out+=type_name(type)+" g_"+n;
            unsigned count;if(!dimension(count))return false;
            if(count)out+="["+std::to_string(count)+"]";
            if(eat("=")) out+="="+expr().text;
        } else out+=expr().text;
        out+=";\n"; return error.empty() && need(";");
    }
    bool parse() {
        if(!need("#")||!need("version"))return false;
        language=atoi(peek().c_str());
        if(language!=110 && language!=120 && language!=130 && language!=140 && language!=150 && language!=330)
            return fail("unsupported GLSL version");
        ++pos;eat("core");eat("compatibility");
        points=vertex && std::find(tokens.begin(),tokens.end(),"gl_PointSize")!=tokens.end();
        legacy_color=!vertex && std::find(tokens.begin(),tokens.end(),"gl_FragColor")!=tokens.end();
        if(legacy_color){types["gl_FragColor"]="vec4";module.outputs.push_back({"vec4","gl_FragColor",0,false});declarations+="static float4 g_gl_FragColor;";}

        types["gl_Position"]="vec4"; types["gl_InstanceID"]="int"; types["gl_VertexID"]="int";
        types["gl_FragCoord"]="vec4"; if(vertex) types["gl_PointSize"]="float";
        while(pos<tokens.size()) {
            if(eat("precision")) {
                if(!eat("mediump") && !eat("highp") && !eat("lowp"))return fail("invalid precision");
                std::string type;if(!name(type)||!need(";"))return false;
                continue;
            }
            if(peek()=="attribute")tokens[pos]="in";
            if(peek()=="varying")tokens[pos]=vertex?"out":"in";
            if(eat("const")) {
                std::string t,n;
                if(!name(t)||type_name(t).empty()||!name(n)||!need("="))return fail("invalid constant declaration");
                types[n]=t;declarations+="static const "+type_name(t)+" g_"+n+"="+expr().text+";";
                if(!need(";"))return false;
                continue;
            }
            if(eat("struct")) {
                std::string tag;
                if(!name(tag)||!need("{")||structures.count(tag)) return fail("invalid struct");
                declarations+="struct S_"+tag+"{";
                std::vector<Field> fields;
                unsigned end=0,padding=0;
                auto pad=[&](unsigned next){while(end<next){declarations+="uint pad"+std::to_string(padding++)+";";end+=4;}};
                while(!eat("}")) {
                    std::string t,n;unsigned count;
                    if(!name(t)||type_name(t).empty()||!name(n)||!dimension(count)||!need(";")) return fail("invalid struct member");
                    pad(field_offset(end,t,count));fields.push_back({t,n,count,end});
                    declarations+=type_name(t)+" m_"+n+(count?"["+std::to_string(count)+"]":"")+";";
                    end+=span(t,count);
                    if(end>65536)return fail("struct size exceeds uniform buffer limit");
                }
                if(fields.empty()||!need(";")) return fail("invalid struct definition");
                pad((end+15)&~15u);declarations+="};";
                std::string args,body;
                bool constructible=true;
                for(auto &f:fields) {
                    if(f.count){constructible=false;break;}
                    if(!args.empty())args+=",";
                    args+=type_name(f.type)+" a_"+f.name;
                    body+="result.m_"+f.name+"=a_"+f.name+";";
                }
                if(constructible)declarations+="S_"+tag+" construct_"+tag+"("+args+"){S_"+tag+" result=(S_"+tag+")0;"+body+"return result;}";
                structures[tag]=std::move(fields);sizes[tag]=end;continue;
            }
            int loc=-1;
            bool std140=false;
            if(eat("layout")) {
                if(!need("(")) return false;
                if(eat("std140")) std140=true;
                else {
                    if(!need("location")||!need("=")) return false;
                    auto num=peek();
                    if(num.size()>2||num.find_first_not_of("0123456789")!=num.npos) return fail("invalid location");
                    loc=atoi(num.c_str()); ++pos;
                }
                if(!need(")")) return false;
            }
            bool flat=eat("flat"); eat("smooth");
            if(peek()=="in"||peek()=="out"||peek()=="uniform") {
                std::string storage=tokens[pos++], type,n;
                eat("highp")||eat("mediump")||eat("lowp");
                if(!name(type)) return false;
                if(std140 && storage=="uniform" && eat("{")) {
                    if(module.blocks.size()>=12) return fail("too many uniform blocks");
                    int slot=1+int(module.blocks.size());
                    module.blocks.push_back({"block",type,slot,false});
                    declarations+="cbuffer B_"+type+":register(b"+std::to_string(slot)+"){";
                    std::string block_name=type;
                    size_t first_member=module.members.size();
                    std::map<std::string,std::string> symbols;
                    UINT offset=0;
                    while(!eat("}")) {
                        std::string member;
                        unsigned count;
                        if(!name(type)||type_name(type).empty()||!name(member)||!dimension(count)||!need(";")) return fail("unsupported block member");
                        offset=field_offset(offset,type,count);
                        if(offset+span(type,count)>65536)return fail("uniform block size limit");
                        reflect(block_name,member,type,offset,count);
                        std::string symbol=block_name+"_field_"+member;
                        symbols[member]=symbol;types[symbol]=type;
                        static constexpr char swizzle[]="xyzw";
                        declarations+=type_name(type)+" g_"+symbol+(count?"["+std::to_string(count)+"]":"")+":packoffset(c"+std::to_string(offset/16)+
                            (offset%16?"."+std::string(1,swizzle[offset%16/4]):"")+");";
                        offset+=span(type,count);
                        if(offset>65536)return fail("uniform block size limit");
                    }
                    module.sizes[block_name]=(offset+15)&~15u;
                    declarations+="};\n";
                    if(!eat(";")) {
                        std::string instance;
                        if(!name(instance)||!need(";"))return fail("invalid block instance");
                        instances[instance]=std::move(symbols);
                        for(size_t i=first_member;i<module.members.size();++i)
                            module.members[i].name=block_name+"."+module.members[i].name;
                    } else for(auto &sym:symbols) {
                        types[sym.first]=types[sym.second];
                        declarations+="\n#define g_"+sym.first+" g_"+sym.second+"\n";
                    }
                    continue;
                }
                unsigned count;
                if((type_name(type).empty() && !sampler(type)) || !name(n) || !dimension(count) || !need(";")) return fail("unsupported declaration");
                types[n]=type;
                auto &vars=storage=="in"?module.inputs:storage=="out"?module.outputs:module.uniforms;
                if(structures.count(type)) {
                    if(storage!="uniform")return fail("struct interface requires uniform storage");
                    declarations+="static "+type_name(type)+" g_"+n+(count?"["+std::to_string(count)+"]":"")+";";
                    if(!add_struct_uniform(type,n,"g_"+n,count))return false;
                    continue;
                }
                if(count) {
                    if(storage!="uniform" || vars.size()+count>16) return fail("uniform array slot limit");
                    arrays[n]=count;
                    if(!sampler(type)) declarations+="static "+htype(type)+" g_"+n+"["+std::to_string(count)+"];";
                    for(unsigned i=0;i<count;++i) vars.push_back({type,n+"["+std::to_string(i)+"]",int(vars.size()),false});
                    continue;
                }
                if(vars.size()>=16) return fail("interface slot limit");
                if(loc<0) loc=int(vars.size());
                if(loc>=16) return fail("location exceeds slot limit");
                vars.push_back({type,n,loc,flat});
                if(storage!="uniform") declarations+="static "+htype(type)+" g_"+n+";\n";
            } else {
                std::string type,n;
                if(!name(type)||type_name(type).empty()||!name(n)||!need("(")) return fail("unsupported top-level declaration");
                types[n]=type;
                functions+=type_name(type)+" g_"+n+"(";
                auto outer=types;
                if(peek()=="void" && peek(1)==")")++pos;
                if(!eat(")")) {
                    do {
                        std::string t,param;
                        if(!name(t)||type_name(t).empty()||!name(param)) return fail("unsupported function parameter");
                        types[param]=t; functions+=type_name(t)+" g_"+param;
                        if(peek()==",") functions+=",";
                    } while(eat(","));
                    if(!need(")")) return false;
                }
                functions+=")";
                if(!statement(functions)) return false;
                types=std::move(outer);
            }
        }
        return types.count("main") || fail("missing main");
    }
    std::string hlsl(bool fixed_color=false) {
        std::string out=declarations, constants, fields, before, after, cube_helpers;
        for(auto &u:module.uniforms) {
            auto slot=std::to_string(u.slot);
            std::string variable="g_"+u.name;
            auto bracket=u.name.find('[');
            if(uniform_targets.count(u.name)){
                variable="uniform_slot"+slot;
                before+=uniform_targets.at(u.name)+"="+variable+";";
            } else if(bracket!=u.name.npos) {
                variable="g_"+u.name.substr(0,bracket)+"_element"+u.name.substr(bracket+1,u.name.size()-bracket-2);
                if(!sampler(u.type)) before+="g_"+u.name+"="+variable+";";
            }
            if(sampler(u.type)) {
                out+=(u.type=="samplerCube"?"TextureCube ":u.type=="sampler2DArray"?"Texture2DArray ":u.type=="usampler2D"?"Texture2D<uint4> ":u.type=="isampler2D"?"Texture2D<int4> ":"Texture2D ")+variable+":register(t"+slot+");";
                out+="SamplerState "+variable+"_state:register(s"+slot+");";
                if(u.type=="samplerCube"){
                    cube_helpers+="float3 cube_coord_"+variable+"(float3 v,float lod){if(g_seamless!=0)return v;"
                        "uint w,h,levels;"+variable+".GetDimensions(0,w,h,levels);"
                        "uint mip=(uint)clamp(lod,0.,(float)(levels-1));"+variable+".GetDimensions(mip,w,h,levels);"
                        "float3 a=abs(v);float m=max(a.x,max(a.y,a.z));float3 c=clamp(v,-m*(1.-1./w),m*(1.-1./w));"
                        "if(a.z>=a.x && a.z>=a.y)c.z=v.z;else if(a.y>=a.x)c.y=v.y;else c.x=v.x;return c;}";
                }
                if(u.type=="sampler2DArray")out+="int3 size_"+variable+"(int lod){uint w,h,d,levels;"+variable+".GetDimensions(lod,w,h,d,levels);return int3(w,h,d);}";
                else out+="int2 size_"+variable+"(int lod){uint w,h,levels;"+variable+".GetDimensions(lod,w,h,levels);return int2(w,h);}";
            } else constants+=htype(u.type)+" "+variable+":packoffset(c"+std::to_string(u.slot*4)+");";
        }
        out+="cbuffer Uniforms:register(b0){"+constants+"int g_gl_InstanceID:packoffset(c64);float g_fbHeight:packoffset(c65);float g_seamless:packoffset(c65.y);};";
        out+=cube_helpers;
        out+="static float g_gl_PointSize; static int g_gl_VertexID; static float4 g_gl_Position,g_gl_FragCoord;";
        out+=functions;
        auto byname=[](auto &a,auto &b){return a.name<b.name;};
        if(vertex) std::sort(module.outputs.begin(),module.outputs.end(),byname);
        else std::sort(module.inputs.begin(),module.inputs.end(),byname);
        for(auto &a:module.inputs) {
            auto semantic=vertex?"ATTR"+std::to_string(a.slot):fixed_color?"COLOR":"GLV_"+a.name;
            fields+=(a.flat?"nointerpolation ":"")+htype(a.type)+" f_"+a.name+":"+semantic+";";
            before+="g_"+a.name+"=i.f_"+a.name+";";
        }
        out+="struct Input{"+std::string(vertex?"uint id:GLID;":"float4 position:SV_Position;")+fields+"};";
        fields.clear();
        for(auto &a:module.outputs) {
            auto semantic=vertex?"GLV_"+a.name:"SV_Target"+std::to_string(a.slot);
            fields+=(a.flat?"nointerpolation ":"")+htype(a.type)+" f_"+a.name+":"+semantic+";";
            after+="o.f_"+a.name+"=g_"+a.name+";";
        }
        out+="struct Output{"+std::string(vertex?"float4 position:SV_Position;":"")+(points?"float pointSize:GLSIZE;":"")+fields+"};";
        out+="Output entry(Input i){Output o;"+before;
        out+=vertex?"g_gl_VertexID=i.id;":"g_gl_FragCoord=i.position;g_gl_FragCoord.y=g_fbHeight-i.position.y;";
        out+="g_main();"+after;
        if(points) out+="o.pointSize=g_gl_PointSize;";
        if(vertex) out+="o.position=g_gl_Position;o.position.z=(o.position.z+o.position.w)*0.5;";
        return out+"return o;}";
    }
};
bool compile_module(CoreShader &shader,bool fixed_color=false)
{
    shader.module={};
    if(shader.source.size()>1024*1024){shader.module.log="Shader exceeds 1 MiB";return false;}
    GLSLCompiler compiler(shader.module,shader.stage==GL_VERTEX_SHADER);
    HMODULE dll=LoadLibraryExW(L"d3dcompiler_47.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
    auto preprocess=dll?reinterpret_cast<decltype(&D3DPreprocess)>(GetProcAddress(dll,"D3DPreprocess")):nullptr;
    std::string input,expanded,version="#version 330 core";
    auto lines=[](const std::string &src,auto line) {
        for(size_t at=0;at<src.size();) {
            auto end=src.find('\n',at);
            line(src.substr(at,end==src.npos?end:end-at));
            if(end==src.npos)break;
            at=end+1;
        }
    };
    lines(shader.source,[&](std::string line){
        auto start=line.find_first_not_of(" \t\r");
        if(start!=line.npos && line.compare(start,8,"#version")==0)version=line.substr(start);
        else if(start!=line.npos && line.compare(start,10,"#extension")==0) shader.module.log+="Ignored "+line.substr(start)+"\n";
        else input+=line;
        input+="\n";
    });
    ID3DBlob *processed=nullptr,*diagnostic=nullptr;
    auto number=version.find_first_of("0123456789");
    std::string version_number=number==version.npos?"330":std::to_string(atoi(version.c_str()+number));
    D3D_SHADER_MACRO predefined[]={{"__VERSION__",version_number.c_str()},{nullptr,nullptr}};
    HRESULT pre=preprocess?preprocess(input.data(),input.size(),"GLSL",predefined,nullptr,&processed,&diagnostic):E_FAIL;
    if(diagnostic){shader.module.log+=static_cast<const char *>(diagnostic->GetBufferPointer());diagnostic->Release();}
    if(processed){
        lines(static_cast<const char *>(processed->GetBufferPointer()),[&](std::string line){
            if(line.rfind("#line",0)!=0) expanded+=line+"\n";
        });
        processed->Release();
    }
    if(FAILED(pre)||!compiler.lex(version+"\n"+expanded)||!compiler.parse()) {
        shader.module.log+=FAILED(pre)?"Preprocessing failed":compiler.error;
        if(dll)FreeLibrary(dll);
        return false;
    }
    auto source=compiler.hlsl(fixed_color);
    auto compile=dll?reinterpret_cast<decltype(&D3DCompile)>(GetProcAddress(dll,"D3DCompile")):nullptr;
    ID3DBlob *code=nullptr,*log=nullptr;
    HRESULT hr=compile?compile(source.data(),source.size(),"GLSL330",nullptr,nullptr,"entry",
        compiler.vertex?"vs_4_0":"ps_4_0",D3DCOMPILE_ENABLE_STRICTNESS,0,&code,&log):E_FAIL;
    if(log) { shader.module.log+=static_cast<const char *>(log->GetBufferPointer()); log->Release(); }
    if(code) {
        auto bytes=static_cast<const unsigned char *>(code->GetBufferPointer());
        shader.module.code.assign(bytes,bytes+code->GetBufferSize()); code->Release();
    }
    if(dll) FreeLibrary(dll);
    if(FAILED(hr) && shader.module.log.empty()) shader.module.log="System HLSL compiler unavailable";
    return SUCCEEDED(hr);
}

bool compile_compat_color(ID3D11Device *device,ID3D11PixelShader **out)
{
    CoreShader shader;
    shader.stage=GL_FRAGMENT_SHADER;
    shader.source="#version 330 core\nin vec4 primary;out vec4 pixel;void main(){pixel=primary;}";
    if(!compile_module(shader,true))return false;
    return SUCCEEDED(device->CreatePixelShader(shader.module.code.data(),shader.module.code.size(),nullptr,out));
}
