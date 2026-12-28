// Local macOS smoke test, linked to Rack, no GUI or installed plugin required.
#include <rack.hpp>
#include <cassert>
#include <dlfcn.h>
#include <cstdio>
using namespace rack;
#include "../rack/Carbon.cpp"
struct Fake : midi::Driver {
    midi::InputDevice dev;
    midi::Input* active=nullptr;
    std::vector<int> getInputDeviceIds() override { return {0,1}; }
    std::string getInputDeviceName(int i) override { return i?"CARBON Port 3":"Other"; }
    midi::InputDevice* subscribeInput(int i,midi::Input* p) override {
        assert(i==1); active=p; return &dev;
    }
    void unsubscribeInput(int,midi::Input*) override { active=nullptr; }
};
void testStream() {
    auto fake=new Fake;
    midi::addDriver(21,fake);
    auto m=new Carbon;
    m->poll(); assert(fake->active);
    for(auto& o:m->outputs) o.channels=1;
    midi::Message msg;
    msg.bytes={240,0,1,114,73,99,1,0,0,0,0,5,16,0,17,0,18,0,19,0,247};
    Module::ProcessArgs a{48000,1.f/48000,0};
    for(;a.frame<720;a.frame++) {
        if(a.frame%192==0) {
            msg.bytes[7]=a.frame/192; msg.bytes[10]=a.frame/48;
            fake->active->onMessage(msg);
        }
        m->process(a);
    }
    for(int i=0;i<4;i++) {
        float v=m->outputs[i].getVoltage();
        assert(v==m->outputs[8].getVoltage(i) && std::abs(v-i*128.f/431.25f)<.0001f);
        assert(m->outputs[4+i].getVoltage()==m->outputs[9].getVoltage(i));
        assert(m->outputs[4+i].getVoltage()==(i%2?0:10));
    }
    m->select("",""); m->poll(); m->process(a);
    assert(!fake->active && !m->outputs[9].getVoltage() && m->outputs[8].getVoltage(3)>0);
    m->select("","CARBON Port 3"); m->poll(); fake->active->onMessage(msg);
    delete m; assert(!fake->active);
    puts("Mock MIDI selection, polyphony, disconnect and teardown OK");
}
int main(int argc,char** argv) {
    assert(argc==2);
    void* h=dlopen(argv[1],RTLD_NOW);
    if(!h) { puts(dlerror()); return 1; }
    Context context;
    contextSet(&context);
    context.engine=new engine::Engine;
    Plugin p;
    p.slug="CarbonVirtualCV"; p.version="2.0.0";
    auto load=reinterpret_cast<void(*)(Plugin*)>(dlsym(h,"init"));
    assert(load); load(&p);
    assert(p.models.size()==1);
    auto model=p.models.front();
    assert(model->slug=="CarbonUSB");
    auto m=model->createModule();
    assert(m->outputs.size()==10);
    for(auto& o:m->outputs) o.channels=1;
    Module::ProcessArgs args{48000,1.f/48000,0};
    m->process(args);
    for(int i=0;i<10;i++) {
        assert(m->outputs[i].getChannels()==(i<8?1:4));
        assert(m->outputs[i].getVoltage()==0);
    }
    auto settings=json_pack("{s:s,s:s}","driver","CoreMIDI","device","test");
    m->dataFromJson(settings);
    m->params[0].setValue(16);
    auto state=m->toJson();
    auto copy=model->createModule();
    // No application-wide plugin registry in this harness.
    copy->paramsFromJson(json_object_get(state,"params"));
    copy->dataFromJson(json_object_get(state,"data"));
    auto restored=copy->dataToJson();
    assert(json_equal(settings,restored) && copy->params[0].getValue()==16);
    json_decref(settings); json_decref(restored); json_decref(state);
    delete m; delete copy;
    puts("Rack plugin load, outputs and serialization OK");
    testStream();
}
