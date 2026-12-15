#include"vcm/uds_server.hpp"
#include<fstream>//从底层硬件获得熵随机数
#include<iostream>
#include<thread>
#include<future>
#include<utility>


UdsServer::UdsServer(IsoTpSender& sender, IsoTpReceiver& receiver, UdsTiming timing):
    sender(sender), receiver(receiver), timing_(timing){
    // 初始截止时刻：此时 session 还是 DEFAULT、不参与判定，设成"从现在起一个 S3"最直观
    s3_deadline = std::chrono::steady_clock::now() + timing_.s3_timeout;
    registerServerMap();
};

void UdsServer::registerServerMap(){
    server_map[0x10] = [this](const std::vector<uint8_t>&req){handle_0x10(req);};
    server_map[0x3E] = [this](const std::vector<uint8_t>&req){handle_0x3E(req);};
    server_map[0x22] = [this](const std::vector<uint8_t>&req){handle_0x22(req);};
    server_map[0x27] = [this](const std::vector<uint8_t>&req){handle_0x27(req);};
    server_map[0x2E] = [this](const std::vector<uint8_t>&req){handle_0x2E(req);};
    server_map[0x31] = [this](const std::vector<uint8_t>&req){handle_0x31(req);};
    server_map[0x14] = [this](const std::vector<uint8_t>&req){handle_0x14(req);};
    server_map[0x19] = [this](const std::vector<uint8_t>&req){handle_0x19(req);};
}

void UdsServer::handleRequest(const std::vector<uint8_t>& req){// 请求SID 子功能(可选) 数据 
    if(req.empty())return;

    // 记账：本次请求把 S3 截止时刻推到 now + S3。
    // 只在"处理请求"时写，超时判定在 checkS3Timeout 里读 —— 两者同属一个 poll 线程，无竞云。
    s3_deadline = std::chrono::steady_clock::now() + timing_.s3_timeout;
    uint8_t sid = req[0];
    auto it = server_map.find(sid);
    if(it != server_map.end()){
        it->second(req);
    }else{
        sendNRC(sid,0x11);
    }
}

void UdsServer::registerReadDID(uint16_t did, std::function<std::vector<uint8_t>()> read_Fnc){
    readFnc[did] = read_Fnc;
}

void UdsServer::handle_0x10(const std::vector<uint8_t>& req){
    if(req.size() < 2) {
        sendNRC(req[0],0x13);
        return;
    }
    uint8_t sub_func = req[1] & 0x7F;
    switch(sub_func){
        case 0x01 :{
        session = Session::DEFAULT;
        unlock_level1 = false;
        unlock_level3 = false;
        }
        break;

        case 0x02 :{
        session = Session::PROGRAMMING;
        unlock_level1 = false;
        unlock_level3 = false;
        }
        break;

        case 0x03 :{
        session = Session::EXTENDED;
        unlock_level1 = false;
        unlock_level3 = false;
        }
        break;

        default:
        sendNRC(req[0], 0x12); 
        return;
    }
    current_seed = 0;
    std::vector<uint8_t> resp = {0x50, sub_func, 0x00,0x42,0x01,0xF4};
    sender.send(resp);
}

void UdsServer::handle_0x3E(const std::vector<uint8_t>& req){
    if(req.size() != 2){
         sendNRC(req[0],0x13);
         return;
    }
    uint8_t sub_func = req[1] & 0x7F;

    std::vector<uint8_t> resp = {0x7E,sub_func};
    sender.send(resp);
}

void UdsServer::handle_0x22(const std::vector<uint8_t>& req){

    if(req.size() != 3){
        sendNRC(req[0],0x13);
        return;
    }
    uint16_t Did = (req[1] << 8) | req[2];
    auto it = readFnc.find(Did);

    if(it == readFnc.end()){
        sendNRC(req[0],0x31);
        return;
    }
        std::vector<uint8_t> data = it->second();
        std::vector<uint8_t> resp;
        resp.push_back(0x62);
        resp.push_back(req[1]);
        resp.push_back(req[2]);
        resp.insert(resp.end(),data.begin(),data.end());
        sender.send(resp);
}

void UdsServer::sendNRC(uint8_t sid, uint8_t nrc){
    std::vector<uint8_t> resp = {0x7F,sid,nrc};
    sender.send(resp);
}

uint32_t UdsServer::getRandNum(){
    uint32_t seed = 0;
    std::ifstream urandom("/dev/urandom",std::ios::in|std::ios::binary);
    if(urandom){
        urandom.read(reinterpret_cast<char*>(&seed),sizeof(seed));
    }
    return seed;
}

bool UdsServer::isLockout(){
    // 下面两个魔数都是 OEM 标定量，不是 14229 规定值：
    //   3    = attempt_limit（common: 3；个别 OEM 用 1 或 5）
    //   10   = attemptCounterDelayTimer，单位秒（common: 10s / 30s / 60s）
    if(failed_attempts < 3){
        return false;
    }

    auto now = std::chrono::steady_clock::now();
    auto duration = std::chrono::duration_cast<std::chrono::seconds>(now - lockout_time).count();

    if(duration < 10){
        return true;
    }else{
        // 这里是第二个清零点：锁定延时到期后计数归零。
        // 14229 允许两种 OEM 策略——“到期只解冻”或“到期即重置”，本项目选后者，
        // 等价于「每 10 秒送 3 次尝试」。若要改成前者，只删这一行（并把 lockout_time 一起处理）。
        //
        // 注意它和 checkS3Timeout() 里「S3 超时不清 failed_attempts」并不矛盾：
        // 那是会话保活超时（不该给攻击者送重置机会），这是锁定计时结束，两条独立路径。
        // 另：duration_cast<seconds> 是向零截断，所以实际解锁落点在 10.0~10.999s 之间。
        failed_attempts = 0;
        return false;
    }
}

void UdsServer::checkS3Timeout(){
    // 刻意不清 failed_attempts / lockout_time：
    // 14229 只规定"成功解锁"或"上电"才清零。若 S3 超时也清，
    // 攻击者可以等着话超时来重置爆破计数（实测过这条路径）
    if(session == Session::DEFAULT){
        return;
    }

    // 只做一次比较：无论停摆了 8 秒还是 8 小时，都在这里一次性结算掉。
    // 旧实现用 "now - last_active > 5000"，停摆恢复后第一帧若先刷新 last_active，
    // 就会导致 S3 永不超时（实测可绕过安全访问）——所以改成绝对截止时刻。
    if(std::chrono::steady_clock::now() < s3_deadline){
        return;
    }

    session = Session::DEFAULT;
    current_seed = 0;
    unlock_level1 = false;
    unlock_level3 = false;
    routing_running = false;
    std::cout<<"[UDS] Session 3 timeout"<<std::endl;
}

void UdsServer::registerKeyAlgorithm(SecurityLevel level, std::function<uint32_t(uint32_t)> algo){
    safeFnc[level] = algo;
}

void UdsServer::handle_0x27(const std::vector<uint8_t>& req){
    if(req.size() < 2){
        sendNRC(req[0],0x13);
        return;
    }

    uint8_t sub_func = req[1];
    bool is_req_seed = (sub_func % 2 != 0);//判断为奇数
    SecurityLevel level;
    if(sub_func == 0x01 || sub_func == 0x02){
        level = SecurityLevel::LEVEL_1;
    }else if(sub_func == 0x05 || sub_func == 0x06){
        level = SecurityLevel::LEVEL_3;
    }else{
        sendNRC(req[0],0x12);
        return;
    }

    if (!is_req_seed && req.size() != 6) { // sendKey 的长度检查提前
        sendNRC(req[0], 0x13); return;
    }
    if(isLockout()){//强制锁定
        sendNRC(req[0],0x37);
        return;
    }
    //请求种子
    if(is_req_seed){
        current_seed = getRandNum();
        std::vector<uint8_t> resp;
        resp.push_back(0x67);
        resp.push_back(sub_func);
        resp.push_back((current_seed >> 24) & 0xFF);
        resp.push_back((current_seed >> 16) & 0xFF);
        resp.push_back((current_seed >> 8) & 0xFF);
        resp.push_back(current_seed & 0xFF);
        sender.send(resp);
        return;
    }

    if(current_seed == 0){
        sendNRC(req[0],0x24);
        return;
    }
    //提取发送的key
    uint32_t received_key = 0;
    for(size_t i = 2; i < req.size();i++){
        received_key = (received_key << 8);
        received_key |= req[i];
    }
    //找算法
    auto it = safeFnc.find(level);
    if(it == safeFnc.end()){
        sendNRC(req[0],0x11);
        return;
    }
    //通过算法计算到真实key
    uint32_t expect_key = it->second(current_seed);

    if(expect_key == received_key){
        if(level == SecurityLevel::LEVEL_1) {
            unlock_level1 = true;
        }
        if(level == SecurityLevel::LEVEL_3) {
            unlock_level3 = true;
        } 
        failed_attempts = 0;
        current_seed = 0;
        std::vector<uint8_t> resp = {0x67,sub_func};
        sender.send(resp);
    }else{
        failed_attempts++;
        current_seed = 0;
        if(failed_attempts < 3){
            sendNRC(0x27,0x35);
        }else if(failed_attempts == 3){
            lockout_time = std::chrono::steady_clock::now();
            sendNRC(0x27,0x36);
        }
        
    }
}

int UdsServer::getLockMessage(){
    if(unlock_level1) return 1;
    if(unlock_level3) return 3;
    return 0;
}


void UdsServer::handle_0x2E(const std::vector<uint8_t>& req){
    if(session == Session::DEFAULT){
        sendNRC(req[0],0x33);
        return;
    }
    if(!unlock_level1 && !unlock_level3){
    sendNRC(req[0],0x33);
    return;
    }
    if(req.size() < 4){
        sendNRC(req[0],0x13);
        return;
    }
    uint16_t did = (req[1] << 8) | req[2];
    auto it = writeFnc.find(did);
    if(it == writeFnc.end()){
        sendNRC(req[0],0x31);
        return;
    }
    bool success = it->second(std::vector<uint8_t>(req.begin() + 3,req.end()));
   if(!success){
    sendNRC(req[0],0x22);
    return;
   }
   std::vector<uint8_t> resp = {0x6E,req[1],req[2]};
   sender.send(resp);
}

void UdsServer::handle_0x31(const std::vector<uint8_t>& req){
    if(req.size() < 4){
        sendNRC(req[0],0x13);
        return;
    }
    uint8_t sub_func = req[1];
    uint16_t rid = (req[2] << 8) | req[3];
    if(sub_func != 0x01 && sub_func != 0x02 && sub_func != 0x03){
        sendNRC(req[0],0x12);
        return;
    }

    auto it = routingFnc.find(rid);
    if(it == routingFnc.end()){
        sendNRC(req[0],0x31);
        return;
    }

    if(sub_func == 0x01 && routing_running){
        sendNRC(req[0],0x24);
        return;
    }

    std::vector<uint8_t> params = {req.begin() + 4,req.end()};

    auto res = it->second(sub_func,params);
   
    if(res.has_value()){//短任务
        if(sub_func == 0x01) routing_running = true;
        if(sub_func == 0x02) routing_running = false;

        std::vector<uint8_t> resp = {0x71,req[1],req[2],req[3]};
        std::vector<uint8_t> data = res.value();
        resp.insert(resp.end(),data.begin(),data.end());
        sender.send(resp);
    }else{
        //长任务或者没有executeAsyncTask已经在执行了
        return;
    }
}

void UdsServer::registerRouting(uint16_t rid, std::function<std::optional<std::vector<uint8_t>>
    (uint8_t sub_fnc, const std::vector<uint8_t>& req_data)> routing_func){
        routingFnc[rid] = routing_func;
}

void UdsServer::registerDIDWrite(uint16_t did, std::function<bool(const std::vector<uint8_t>&)> write_func){
    writeFnc[did] = write_func;
}

void UdsServer::handle_0x14(const std::vector<uint8_t>& req){
    if(req.size() != 4) {sendNRC(req[0],0x13); return;}
    dtc_manager.clearAllDtc();
    sender.send({0x54});
}

void UdsServer::handle_0x19(const std::vector<uint8_t>& req){
    if(req.size() < 3){
        sendNRC(req[0],0x13);
        return;
    }
    uint8_t sub_func = req[1];
    switch(sub_func){
        case 0x01 : {//读取DTC数量
            uint8_t mask = req[2];
            size_t DtcCount = dtc_manager.getDtcCount(mask);
            std::vector<uint8_t> resp = {0x59,sub_func,mask,static_cast<uint8_t>(DtcCount & 0xFF)};
            sender.send(resp);
            break;
        }
        case 0x02 : {//读取DTC列表
            uint8_t mask = req[2];
            std::vector<DtcRecord> DTClist = dtc_manager.getDtcList(mask);
            std::vector<uint8_t> resp = {0x59,sub_func,mask};
            for(size_t i = 0; i < DTClist.size();++i){
                uint32_t code = DTClist[i].code;
                resp.push_back((code >> 16) & 0xFF);
                resp.push_back((code >> 8) & 0xFF);
                resp.push_back(code & 0xFF);
                resp.push_back(DTClist[i].status);
            }
            sender.send(resp);
            break;
        }
        default:
            sendNRC(req[0],0x12);
            return;
    }
}

//在registerRouting内部调用用于长任务
//是否为长任务需要工程师自己判断
void UdsServer::executeAsyncTask(uint16_t sid,std::function<std::vector<uint8_t>()> longTimeTask){
    if(has_peding_.load(std::memory_order_acquire)){//上一个长任务还没有完成
        std::cout<<"上一个长任务还没有完成,你先别来"<<std::endl;
        sendNRC(static_cast<uint8_t>(sid),0x21);
        return;
    }
    auto fut = std::async(std::launch::async,std::move(longTimeTask));

    sendNRC(static_cast<uint8_t>(sid),0x78);
    peding_ = PedingAsync{std::move(fut),sid,std::chrono::steady_clock::now()};
    has_peding_.store(true,std::memory_order_release);
}

// 由 poll() 每轮调用。核心是 wait_for(0)：只“问”不“等”，绝不阻塞调度器线程。
void UdsServer::pollPedingAsync(){
   if(!has_peding_.load(std::memory_order_acquire)) return;
    //长任务完成
    
   if(peding_->fut.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready){
       uint8_t sid = static_cast<uint8_t>(peding_->sid);
       std::vector<uint8_t> resp;
       try{
        resp = peding_->fut.get();
       }catch(...){
         peding_.reset();
         has_peding_.store(false,std::memory_order_release);
         sendNRC((sid),0x10);
         return;
       }
       peding_.reset();
       has_peding_.store(false,std::memory_order_release);
       if(!resp.empty()){
          sender.send(resp);
       }else{
          sendNRC(sid,0x22);//获取的数据为空
       }
       return ;
   }

   auto now = std::chrono::steady_clock::now();
   if(now - peding_->last_nrc >= timing_.nrc78_interval){
        sendNRC(static_cast<uint8_t>(peding_->sid),0x78);
        peding_->last_nrc = now;
        return ;
   }
}

bool UdsServer::poll(int timeout_ms){//单次轮询调用
    std::vector<uint8_t> req;
    bool got = receiver.receive(req,timeout_ms);
    checkS3Timeout();
    if(got){
        handleRequest(req);
    }
    
    pollPedingAsync();

    return got;
}

void UdsServer::shutdown(){//调用析构函数是会阻塞等待长任务完成,我选则显式析构并且打日志
    //为什么不使用thread.detach()?因为使用detach就不能使用this
    //而且detach后，线程会处于无法观测无法取消的状态
    if(!has_peding_.load(std::memory_order_acquire)) return;
    uint16_t sid = peding_->sid;
    std::cout<<"[UDS_SERVER]: 正在等待长任务完成,SID:0x"
    <<std::hex<<sid<<std::dec<<std::endl;

    auto start = std::chrono::steady_clock::now();

    peding_->fut.wait();
    try { peding_->fut.get(); }                 // shared_future::get() 会 rethrow
        catch(const std::exception& e){ std::cout << "[UDS_SERVER]: 长任务失败: " << e.what() << std::endl; }
        catch(...){ std::cout << "[UDS_SERVER]: 长任务失败(未知异常)" << std::endl; }
    auto during = std::chrono::duration_cast<std::chrono::milliseconds>
    (std::chrono::steady_clock::now() - start).count();

    std::cout<<"[UDS_SERVER]: 长任务已经完成耗时："<<during<< " ms" << std::endl;
    peding_.reset();
    has_peding_.store(false,std::memory_order_release);
}