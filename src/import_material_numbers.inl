// Continuous material parameters may be repaired; structural/mode checks stay strict.
struct MaterialRepairCollector {
    MaterialCorrections& output;
    std::size_t material=std::numeric_limits<std::size_t>::max();
    std::vector<std::string> current;
    explicit MaterialRepairCollector(MaterialCorrections& value):output(value){}
    void record(std::size_t index,const std::string& property,std::string message){
        if(material!=index){material=index;current.clear();}
        // Surface and full-MToon readers inspect overlapping fields. Count once.
        if(std::find(current.begin(),current.end(),property)!=current.end())return;
        current.push_back(property);++output.count;
        if(output.details.size()<MaterialCorrections::detail_limit)output.details.push_back(std::move(message));
    }
};
std::string material_number_context(const Json& doc,std::size_t index,const Json& value,const std::string& property,double low,double high){
    const auto& material=doc.at("materials").at(index);std::string name;
    if(material.contains("name")&&material.at("name").is_string())name=material.at("name").get<std::string>();
    if(name.empty()&&doc.contains("extensions")&&doc.at("extensions").contains("VRM")){
        const auto& vrm=doc.at("extensions").at("VRM");
        if(vrm.contains("materialProperties")){const auto& values=vrm.at("materialProperties");
            if(values.is_array()&&index<values.size()&&values[index].contains("name")&&values[index].at("name").is_string())name=values[index].at("name").get<std::string>();}
    }
    if(name.empty())name="<unnamed>";
    if(name.size()>64){std::size_t end=64;while(end&&(static_cast<unsigned char>(name[end])&0xc0)==0x80)--end;name=name.substr(0,end)+"...";}
    const auto number=value.get<double>();
    const auto original=std::isfinite(number)?value.dump():std::isnan(number)?std::string("NaN"):number<0?std::string("-Infinity"):std::string("Infinity");
    return "material["+std::to_string(index)+"] property="+property+" value="+original+
        " expected=["+Json(low).dump()+','+Json(high).dump()+"] name="+Json(name).dump(-1,' ',true);
}
float material_number(const Json& doc,std::size_t index,const Json& value,const std::string& property,
                      double low,double high,MaterialRepairCollector* repairs,const char* range_error){
    const auto number=value.get<double>();
    if(!std::isfinite(number))fail(std::string(range_error)+": "+material_number_context(doc,index,value,property,low,high));
    const auto corrected=std::clamp(number,low,high);
    if(corrected!=number&&repairs)repairs->record(index,property,"Material value clamped: "+
        material_number_context(doc,index,value,property,low,high)+" clamped="+Json(corrected).dump());
    return static_cast<float>(corrected);
}
std::array<float,4> material_base_color(const Json& doc,std::size_t index,MaterialRepairCollector* repairs=nullptr){
    std::array<float,4> out{1,1,1,1};const auto& material=doc.at("materials").at(index);
    if(!material.contains("pbrMetallicRoughness"))return out;
    const auto& pbr=material.at("pbrMetallicRoughness");require(pbr.is_object(),"Invalid base material object");
    if(!pbr.contains("baseColorFactor"))return out;
    const auto& value=pbr.at("baseColorFactor");require(value.is_array()&&value.size()==4,"Invalid base color shape");
    for(std::size_t c=0;c<out.size();++c){
        require(value[c].is_number(),"Invalid base color number type");
        out[c]=material_number(doc,index,value[c],"pbrMetallicRoughness.baseColorFactor["+std::to_string(c)+']',0,1,repairs,"Invalid base color range");
    }
    return out;
}
