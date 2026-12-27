import java.io.ByteArrayInputStream;
import java.nio.charset.StandardCharsets;
import java.util.concurrent.BlockingQueue;
import java.util.concurrent.LinkedBlockingQueue;
import java.util.concurrent.TimeUnit;
import quickfix.Application;
import quickfix.DefaultMessageFactory;
import quickfix.MemoryStoreFactory;
import quickfix.Message;
import quickfix.Session;
import quickfix.SessionID;
import quickfix.SessionSettings;
import quickfix.SocketInitiator;
import quickfix.field.ClOrdID;
import quickfix.field.CumQty;
import quickfix.field.ExecType;
import quickfix.field.LeavesQty;
import quickfix.field.MassStatusReqID;
import quickfix.field.MassStatusReqType;
import quickfix.field.MsgType;
import quickfix.field.OrdStatus;
import quickfix.field.OrdType;
import quickfix.field.OrderID;
import quickfix.field.OrderQty;
import quickfix.field.OrigClOrdID;
import quickfix.field.Password;
import quickfix.field.Price;
import quickfix.field.SecurityListRequestType;
import quickfix.field.SecurityReqID;
import quickfix.field.Side;
import quickfix.field.Symbol;
import quickfix.field.Text;
import quickfix.field.TimeInForce;
import quickfix.field.TransactTime;
import quickfix.field.Username;
import quickfix.fix44.NewOrderSingle;
import quickfix.fix44.OrderCancelReplaceRequest;
import quickfix.fix44.OrderCancelRequest;
import quickfix.fix44.OrderMassStatusRequest;
import quickfix.fix44.SecurityListRequest;

/**
 * A client of the exchange made with QuickFIX/J, as most clients of a venue are (§ Gateway).
 * QuickFIX/J checks everything the gateway sends against its own FIX 4.4 dictionary, not ours:
 * a message it would refuse fails the run.
 *
 * <p>java Client host port senderCompID password. It logs on, asks for the security list,
 * places an order, replaces it, asks how its orders stand, cancels, has an order refused, and
 * logs out; each step prints a line that begins "step: " (the rest of the output is QuickFIX/J's
 * own log of the session), and the exit status is 0 when all of them went as they should.
 */
public final class Client implements Application {
  private final String password;
  private final BlockingQueue<Message> received = new LinkedBlockingQueue<>();
  private final BlockingQueue<String> events = new LinkedBlockingQueue<>();

  private Client(String password) {
    this.password = password;
  }

  @Override
  public void onCreate(SessionID session) {}

  @Override
  public void onLogon(SessionID session) {
    events.add("logon");
  }

  @Override
  public void onLogout(SessionID session) {
    events.add("logout");
  }

  @Override
  public void toAdmin(Message message, SessionID session) {
    try {
      if (MsgType.LOGON.equals(message.getHeader().getString(MsgType.FIELD))) {
        message.setString(Username.FIELD, session.getSenderCompID());
        message.setString(Password.FIELD, password);
      }
    } catch (quickfix.FieldNotFound impossible) {
      throw new IllegalStateException(impossible);
    }
  }

  @Override
  public void fromAdmin(Message message, SessionID session) {
    try {
      final String type = message.getHeader().getString(MsgType.FIELD);
      // A reject, or a logout that gives a reason, is the gateway objecting to something.
      if (MsgType.REJECT.equals(type) || (MsgType.LOGOUT.equals(type) && message.isSetField(Text.FIELD))) {
        events.add("admin " + type + " " + message.getString(Text.FIELD));
      }
    } catch (quickfix.FieldNotFound impossible) {
      throw new IllegalStateException(impossible);
    }
  }

  @Override
  public void toApp(Message message, SessionID session) {}

  @Override
  public void fromApp(Message message, SessionID session) {
    received.add(message);
  }

  private Message next(String type) throws Exception {
    final Message message = received.poll(15, TimeUnit.SECONDS);
    if (message == null) {
      throw new IllegalStateException("no message where a " + type + " was expected");
    }
    final String got = message.getHeader().getString(MsgType.FIELD);
    if (!type.equals(got)) {
      throw new IllegalStateException("a " + got + " where a " + type + " was expected: " + message);
    }
    return message;
  }

  private static void expect(boolean holds, String what) {
    if (!holds) {
      throw new IllegalStateException(what);
    }
  }

  private void event(String wanted) throws Exception {
    final String got = events.poll(30, TimeUnit.SECONDS);
    expect(wanted.equals(got), "expected " + wanted + ", got " + got);
  }

  private void run(String host, String port, String sender) throws Exception {
    final String settings =
        "[default]\n"
            + "ConnectionType=initiator\n"
            + "BeginString=FIX.4.4\n"
            + "SenderCompID=" + sender + "\n"
            + "TargetCompID=DSE\n"
            + "SocketConnectHost=" + host + "\n"
            + "SocketConnectPort=" + port + "\n"
            + "HeartBtInt=30\n"
            + "ReconnectInterval=1\n"
            + "StartTime=00:00:00\n"
            + "EndTime=00:00:00\n"
            + "ResetOnLogon=Y\n"
            + "UseDataDictionary=Y\n"
            + "DataDictionary=FIX44.xml\n"
            + "[session]\n";
    final SocketInitiator initiator =
        new SocketInitiator(
            this,
            new MemoryStoreFactory(),
            new SessionSettings(new ByteArrayInputStream(settings.getBytes(StandardCharsets.UTF_8))),
            new DefaultMessageFactory());
    initiator.start();
    try {
      event("logon");
      System.out.println("step: logged on");
      final SessionID session = initiator.getSessions().get(0);

      Session.sendToTarget(
          new SecurityListRequest(
              new SecurityReqID("list-1"),
              new SecurityListRequestType(SecurityListRequestType.ALL_SECURITIES)),
          session);
      final Message list = next(MsgType.SECURITY_LIST);
      expect(list.getGroupCount(quickfix.field.NoRelatedSym.FIELD) >= 1, "no securities");
      System.out.println("step: securities " + list.getGroupCount(quickfix.field.NoRelatedSym.FIELD));

      final NewOrderSingle order =
          new NewOrderSingle(
              new ClOrdID("qfj-1"), new Side(Side.BUY), new TransactTime(), new OrdType(OrdType.LIMIT));
      order.set(new Symbol("TESTA"));
      order.set(new OrderQty(10));
      order.set(new Price(95));
      order.set(new TimeInForce(TimeInForce.GOOD_TILL_CANCEL));
      Session.sendToTarget(order, session);
      Message report = next(MsgType.EXECUTION_REPORT);
      expect(report.getChar(ExecType.FIELD) == ExecType.NEW, "not accepted: " + report);
      expect(report.getString(ClOrdID.FIELD).equals("qfj-1"), "another ClOrdID");
      expect(report.getDouble(LeavesQty.FIELD) == 10, "leaves");
      final String orderId = report.getString(OrderID.FIELD);
      System.out.println("step: accepted");

      final OrderCancelReplaceRequest replace =
          new OrderCancelReplaceRequest(
              new OrigClOrdID("qfj-1"),
              new ClOrdID("qfj-2"),
              new Side(Side.BUY),
              new TransactTime(),
              new OrdType(OrdType.LIMIT));
      replace.set(new Symbol("TESTA"));
      replace.set(new OrderQty(20));
      replace.set(new Price(96));
      Session.sendToTarget(replace, session);
      report = next(MsgType.EXECUTION_REPORT);
      expect(report.getChar(ExecType.FIELD) == ExecType.REPLACED, "not replaced: " + report);
      expect(report.getString(OrigClOrdID.FIELD).equals("qfj-1"), "another OrigClOrdID");
      expect(report.getDouble(Price.FIELD) == 96, "price");
      System.out.println("step: replaced");

      // The data service has the order a moment after the engine put its report out.
      Message standing = null;
      for (int attempt = 0; attempt < 50 && standing == null; ++attempt) {
        Session.sendToTarget(
            new OrderMassStatusRequest(
                new MassStatusReqID("status-" + attempt),
                new MassStatusReqType(MassStatusReqType.STATUS_FOR_ALL_ORDERS)),
            session);
        final Message answer = next(MsgType.EXECUTION_REPORT);
        expect(answer.getChar(ExecType.FIELD) == ExecType.ORDER_STATUS, "not a status: " + answer);
        if (answer.getChar(OrdStatus.FIELD) == OrdStatus.NEW
            && answer.getString(OrderID.FIELD).equals(orderId)
            && answer.getDouble(OrderQty.FIELD) == 20) {
          standing = answer;
        } else {
          Thread.sleep(100);
        }
      }
      expect(standing != null, "the order never showed in a mass status");
      expect(standing.getDouble(CumQty.FIELD) == 0, "cumulative quantity");
      System.out.println("step: status");

      final OrderCancelRequest cancel =
          new OrderCancelRequest(
              new OrigClOrdID("qfj-2"), new ClOrdID("qfj-3"), new Side(Side.BUY), new TransactTime());
      cancel.set(new Symbol("TESTA"));
      cancel.set(new OrderQty(20));
      Session.sendToTarget(cancel, session);
      report = next(MsgType.EXECUTION_REPORT);
      expect(report.getChar(ExecType.FIELD) == ExecType.CANCELED, "not cancelled: " + report);
      expect(report.getChar(OrdStatus.FIELD) == OrdStatus.CANCELED, "status");
      System.out.println("step: cancelled");

      // An order that cannot be: refused by the exchange, in a message QuickFIX/J accepts.
      final NewOrderSingle none =
          new NewOrderSingle(
              new ClOrdID("qfj-4"), new Side(Side.BUY), new TransactTime(), new OrdType(OrdType.LIMIT));
      none.set(new Symbol("NOSUCH"));
      none.set(new OrderQty(10));
      none.set(new Price(95));
      Session.sendToTarget(none, session);
      report = next(MsgType.EXECUTION_REPORT);
      expect(report.getChar(ExecType.FIELD) == ExecType.REJECTED, "not rejected: " + report);
      expect(report.getString(Text.FIELD).equals("unknown symbol"), "reason");
      System.out.println("step: rejected");

      Session.lookupSession(session).logout();
      event("logout");
      System.out.println("step: logged out");
      expect(events.isEmpty(), "something else happened: " + events);
    } finally {
      initiator.stop(true);
    }
  }

  public static void main(String[] arguments) {
    try {
      new Client(arguments[3]).run(arguments[0], arguments[1], arguments[2]);
      System.exit(0);
    } catch (Exception failure) {
      System.out.println("step: FAILED: " + failure.getMessage());
      System.exit(1);
    }
  }
}
